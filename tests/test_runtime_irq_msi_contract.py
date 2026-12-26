import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RUNTIME = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()


def body(signature: str) -> str:
    start = RUNTIME.index(signature)
    brace = RUNTIME.index("{", start)
    depth = 0
    for index in range(brace, len(RUNTIME)):
        if RUNTIME[index] == "{":
            depth += 1
        elif RUNTIME[index] == "}":
            depth -= 1
            if depth == 0:
                return RUNTIME[brace + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


class RuntimeMSIHandoffContractTests(unittest.TestCase):
    def test_only_deferred_msi_mask_sets_wake_pending(self):
        filt = body("bool Ath10kPCIDevice::runtimeIRQFilter(")
        deferred = filt.index("maskResult == Ath10kRegisterIO::AccessResult::Deferred")
        set_pending = filt.index("_runtimeIRQWakePending = true", deferred)
        self.assertLess(deferred, set_pending)
        self.assertNotIn("_runtimeIRQWakePending = true", filt[:deferred])

    def test_deferred_msi_repeats_are_coalesced_before_bar_access(self):
        filt = body("bool Ath10kPCIDevice::runtimeIRQFilter(")
        guard = filt.index("_irqMessaged && self->_runtimeIRQWakePending")
        early_return = filt.index("return true", guard)
        next_bar = filt.index("maskRuntimeWorkerIRQLockedResult()")
        self.assertLess(guard, early_return)
        self.assertLess(early_return, next_bar)

    def test_pending_obligation_clears_only_after_successful_unmask_or_stop(self):
        unmask = body("bool Ath10kPCIDevice::unmaskRuntimeWorkerIRQ()")
        self.assertLess(unmask.index("unmaskRuntimeWorkerIRQLocked()"), unmask.index("_runtimeIRQWakePending = false"))
        stop = body("void Ath10kPCIDevice::stopRuntimeWorkerIRQ()")
        self.assertIn("_runtimeIRQWakePending = false", stop)

    def test_action_masks_before_ce_ack_and_service(self):
        action = body("void Ath10kPCIDevice::runtimeIRQAction(")
        self.assertLess(action.index("maskRuntimeWorkerIRQ()"), action.index("kCEHostIS"))
        self.assertLess(action.index("kCEHostIS"), action.index("serviceRuntime()"))

    def test_normal_granted_msi_does_not_claim_software_coalescing(self):
        filt = body("bool Ath10kPCIDevice::runtimeIRQFilter(")
        deferred = filt.index("maskResult == Ath10kRegisterIO::AccessResult::Deferred")
        granted_failure = filt.index("maskResult != Ath10kRegisterIO::AccessResult::Granted")
        self.assertIn("_runtimeIRQWakePending = true", filt[deferred:granted_failure])
        self.assertNotIn("_runtimeIRQWakePending = true", filt[granted_failure:])

    def test_mmio_interrupt_context_is_per_cpu_not_device_shared(self):
        begin = body("Ath10kRegisterIO::AccessResult Ath10kPCIDevice::runtimeMMIOBegin(")
        self.assertIn("ml_at_interrupt_context()", begin)
        self.assertNotIn("_interruptDepth", begin)
        filt = body("bool Ath10kPCIDevice::runtimeIRQFilter(")
        self.assertNotIn("InterruptScope", filt)
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        self.assertNotIn("_interruptDepth", header)


if __name__ == "__main__":
    unittest.main()
