import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RUNTIME = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
HEADER = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()


def body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:i]
    raise AssertionError(f"unterminated function: {signature}")


class RuntimeIRQTimerInterleaveTests(unittest.TestCase):
    def test_timer_and_irq_sources_share_the_same_workloop(self):
        prepare = body(DEVICE, "bool Ath10kPCIDevice::prepareWMIRuntime()")
        start = body(RUNTIME, "const char *Ath10kPCIDevice::startRuntimeWorkerIRQ()")
        self.assertIn("_wmiWorkLoop = getWorkLoop()", prepare)
        self.assertIn("addEventSource(_wmiTimer)", prepare)
        self.assertIn("addEventSource(_runtimeIRQ)", start)
        self.assertIn("_wmiWorkLoop", start)

    def test_timer_serializes_service_with_irq_action(self):
        timer = body(DEVICE, "void Ath10kPCIDevice::wmiTimerFired(")
        action = body(RUNTIME, "void Ath10kPCIDevice::runtimeIRQAction(")
        self.assertIn("serviceRuntime()", timer)
        self.assertIn("serviceRuntime()", action)
        self.assertIn("kIOTimerEventSourceOptionsPriorityWorkLoop", DEVICE)
        self.assertIn("_wmiWorkLoop->addEventSource(_runtimeIRQ)", RUNTIME)

    def test_irq_action_schedules_bounded_timer_before_power_idle(self):
        action = body(RUNTIME, "void Ath10kPCIDevice::runtimeIRQAction(")
        schedule = action.index("_wmiTimer->setTimeoutMS(1)")
        idle = action.index("idleRuntimePower(")
        self.assertLess(schedule, idle)
        self.assertIn("_runtimeIRQDeferred", action)

    def test_timer_masks_and_acknowledges_before_servicing(self):
        timer = body(DEVICE, "void Ath10kPCIDevice::wmiTimerFired(")
        mask = timer.index("maskRuntimeWorkerIRQ()")
        ack = timer.index("kCEHostIS", mask)
        service = timer.index("serviceRuntime()")
        self.assertLess(mask, ack)
        self.assertLess(ack, service)

    def test_timer_checks_remaining_ce_work_before_unmask(self):
        timer = body(DEVICE, "void Ath10kPCIDevice::wmiTimerFired(")
        summary = timer.index("ceWrapperBaseAddress")
        deferred = timer.index("_runtimeIRQDeferred = pending")
        unmask = timer.index("unmaskRuntimeWorkerIRQ()")
        self.assertLess(summary, deferred)
        self.assertLess(deferred, unmask)
        self.assertIn("if (!pending && !self->unmaskRuntimeWorkerIRQ())", timer)

    def test_pending_wake_is_cleared_only_after_verified_unmask_or_stop(self):
        unmask = body(RUNTIME, "bool Ath10kPCIDevice::unmaskRuntimeWorkerIRQ()")
        stop = body(RUNTIME, "void Ath10kPCIDevice::stopRuntimeWorkerIRQ()")
        self.assertLess(unmask.index("unmaskRuntimeWorkerIRQLocked()"), unmask.index("_runtimeIRQWakePending = false"))
        self.assertIn("_runtimeIRQWakePending = false", stop)
        self.assertIn("flush != mask", RUNTIME)

    def test_timer_rearms_when_rx_or_ce_work_remains_or_summary_is_deferred(self):
        timer = body(DEVICE, "void Ath10kPCIDevice::wmiTimerFired(")
        self.assertIn("pending |= ((summary >> 8) & 0x0e) != 0", timer)
        self.assertIn("AccessResult::Deferred", timer)
        self.assertIn("AccessResult::Denied", timer)
        self.assertIn("runtime-irq-summary-fault", timer)
        self.assertIn("setTimeoutMS(self->_wmiLive.pollIntervalMs)", timer)
        self.assertIn("self->_runtimeIRQDeferred = pending", timer)
        action = body(RUNTIME, "void Ath10kPCIDevice::runtimeIRQAction(")
        self.assertIn("AccessResult::Deferred", action)
        self.assertIn('setTimeoutMS(1)', action)

    def test_deferred_flag_is_not_misrepresented_as_a_lock_free_event_queue(self):
        self.assertIn("bool _runtimeIRQDeferred = false", HEADER)
        self.assertNotIn("std::atomic", HEADER)
        self.assertIn("Called only under the work-loop gate", DEVICE)
