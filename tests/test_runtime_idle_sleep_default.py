import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class RuntimeIdleSleepDefaultTests(unittest.TestCase):
    def test_target_idle_sleep_is_hard_disabled(self):
        header = (ROOT / "src/kext/Ath10kRuntimePower.hpp").read_text()
        makefile = (ROOT / "Makefile").read_text()
        self.assertIn("#define ATH10K_RUNTIME_TARGET_IDLE_SLEEP 0", header)
        self.assertNotIn("RUNTIME_TARGET_IDLE_SLEEP ?=", makefile)
        self.assertNotIn("-DATH10K_RUNTIME_TARGET_IDLE_SLEEP=", makefile)

    def test_mmio_hook_never_wakes_or_delays_under_lock(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        start = runtime.index("Ath10kRegisterIO::AccessResult Ath10kPCIDevice::runtimeMMIOBegin(")
        end = runtime.index("void Ath10kPCIDevice::runtimeMMIOEnd", start)
        body = runtime[start:end]
        self.assertIn("if (!self->_runtimePower.awake)", body)
        self.assertIn("AccessResult::Deferred", body)
        self.assertNotIn("_runtimePower.wake(", body)
        self.assertNotIn("IODelay(", body)
        finish_start = runtime.index("bool Ath10kPCIDevice::finishRuntimePower()")
        finish_end = runtime.index("const char *Ath10kPCIDevice::idleRuntimePower", finish_start)
        finish = runtime[finish_start:finish_end]
        self.assertNotIn("_runtimePower.wake(", finish)
        self.assertIn("const bool awake = _runtimePower.awake", finish)

if __name__ == "__main__":
    unittest.main()
