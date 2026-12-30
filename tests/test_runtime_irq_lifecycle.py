import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RUNTIME = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()


def body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


class RuntimeIRQLifecycleTests(unittest.TestCase):
    def test_stop_disarms_under_filter_lock_before_disabling_source(self):
        stop = body(RUNTIME, "void Ath10kPCIDevice::stopRuntimeWorkerIRQ()")
        disarm = stop.index("_runtimeIRQArmed = false")
        disable = stop.index("_runtimeIRQ->disable()")
        self.assertLess(disarm, disable)
        self.assertIn("IOSimpleLockLockDisableInterrupt(_runtimeIRQLock)", stop)
        self.assertIn("IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state)", stop)

    def test_filter_holds_lock_across_ownership_and_mask_decision(self):
        filt = body(RUNTIME, "bool Ath10kPCIDevice::runtimeIRQFilter(")
        lock = filt.index("IOSimpleLockLockDisableInterrupt(self->_runtimeIRQLock)")
        mask = filt.index("maskRuntimeWorkerIRQLockedResult()", lock)
        unlocks = [m.start() for m in re.finditer(re.escape("IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state)"), filt)]
        self.assertLess(lock, filt.index("_runtimeIRQArmed", lock))
        self.assertGreater(unlocks[-1], mask)

    def test_action_revalidates_source_and_runtime_state(self):
        action = body(RUNTIME, "void Ath10kPCIDevice::runtimeIRQAction(")
        guard = action.index("source != self->_runtimeIRQ")
        self.assertLess(guard, action.index("++self->_runtimeIRQWorkers"))
        self.assertIn("!self->_wmiLive.active", action)
        self.assertIn("!self->_runtimeIRQArmed", action)

    def test_release_serializes_then_cancels_timer_before_removing_sources(self):
        release = body(DEVICE, "bool Ath10kPCIDevice::releaseWMIRuntime()")
        run_action = release.index("_wmiWorkLoop->runAction(")
        cancel_timer = release.index("_wmiTimer->cancelTimeout()")
        disable_timer = release.index("_wmiTimer->disable()")
        remove_timer = release.index("removeEventSource(_wmiTimer)")
        stop_irq = release.index("stopRuntimeWorkerIRQ()")
        remove_irq = release.index("removeEventSource(_runtimeIRQ)")
        release_irq = release.index("_runtimeIRQ->release()")
        free_lock = release.index("IOSimpleLockFree(_runtimeIRQLock)")
        release_loop = release.index("_wmiWorkLoop->release()")
        self.assertLess(run_action, cancel_timer)
        self.assertLess(cancel_timer, disable_timer)
        self.assertLess(disable_timer, remove_timer)
        self.assertLess(remove_timer, stop_irq)
        self.assertLess(stop_irq, remove_irq)
        self.assertLess(remove_irq, release_irq)
        self.assertLess(release_irq, free_lock)
        self.assertLess(free_lock, release_loop)

    def test_runtime_stop_does_not_free_event_source_or_lock(self):
        stop = body(RUNTIME, "void Ath10kPCIDevice::stopRuntimeWorkerIRQ()")
        self.assertNotIn("removeEventSource", stop)
        self.assertNotIn("_runtimeIRQ->release()", stop)
        self.assertNotIn("IOSimpleLockFree", stop)

    def test_release_clears_attachment_state_after_removal(self):
        release = body(DEVICE, "bool Ath10kPCIDevice::releaseWMIRuntime()")
        self.assertIn("_runtimeIRQAdded = false", release)
        self.assertIn("_runtimeIRQ = nullptr", release)
        self.assertIn("_runtimeIRQLock = nullptr", release)
        self.assertIn("_wmiWorkLoop = nullptr", release)

    def test_teardown_failures_preserve_callback_owners_and_block_service_free(self):
        release = body(DEVICE, "bool Ath10kPCIDevice::releaseWMIRuntime()")
        self.assertIn("if (gate != kIOReturnSuccess)", release)
        self.assertIn("removeEventSource(_wmiTimer) != kIOReturnSuccess", release)
        self.assertIn("removeEventSource(_runtimeIRQ) != kIOReturnSuccess", release)
        self.assertLess(release.index("removeEventSource(_runtimeIRQ) != kIOReturnSuccess"),
                        release.index("_runtimeIRQ->release()"))
        stop = body(DEVICE, "void Ath10kPCIDevice::stop(IOService *provider)")
        self.assertIn("retain();", stop)
        self.assertIn("_teardownSelfHold = true", stop)
        self.assertLess(stop.index("_teardownSelfHold = true"), stop.index("super::stop(provider)"))
        self.assertIn("!releaseDMA || _dmaQuarantine || !wmiReleased || !rxReleased", stop)
        self.assertIn("return;", stop)
        reserve = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        handles = body(reserve, "bool releaseHandles()")
        self.assertIn("removeEventSource(_timer) != kIOReturnSuccess", handles)
        self.assertLess(handles.index("removeEventSource(_timer) != kIOReturnSuccess"),
                        handles.index("_timer->release()"))


if __name__ == "__main__":
    unittest.main()
