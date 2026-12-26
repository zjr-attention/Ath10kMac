from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


class DiagnosticLifecycleAuditTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        cls.header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        cls.runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        cls.power = (ROOT / "src/runtime/Ath10kPower.cpp").read_text()
        cls.doc = (ROOT / "docs/R07-R-DIAGNOSTIC-LIFECYCLE-AUDIT.md").read_text()

    def test_registry_entry_id_is_not_misrepresented_as_diagnostic_generation(self):
        self.assertIn('setProperty("Ath10kPMDriverGeneration", getRegistryEntryID(), 64)', self.device)
        self.assertIn("not a driver-instance generation", self.doc)
        self.assertNotIn('setProperty("Ath10kDiagnosticGeneration"', self.device)

    def test_runtime_stop_is_guarded_by_prepared_or_active_state(self):
        body = self.device.split("void Ath10kPCIDevice::endWMIRuntime", 1)[1].split("void Ath10kPCIDevice::releaseWMIRuntime", 1)[0]
        self.assertIn("if (!_wmiLive.prepared && !_wmiLive.active)", body)
        self.assertIn("endWMIRuntime()", self.doc)

    def test_irq_preparation_resets_observed_counter(self):
        body = self.device.split("bool Ath10kPCIDevice::prepareIRQParity()", 1)[1]
        self.assertIn("_irqObservedCount = 0", body)
        self.assertIn("counter epoch", self.doc)

    def test_stop_and_free_both_run_power_teardown(self):
        stop_body = self.device.split("void Ath10kPCIDevice::stop(IOService *provider)", 1)[1].split("void Ath10kPCIDevice::free()", 1)[0]
        free_body = self.device.split("void Ath10kPCIDevice::free()", 1)[1]
        self.assertIn("preparePowerTeardown()", stop_body)
        self.assertIn("preparePowerTeardown()", free_body)

    def test_pm_teardown_marks_stopping_and_blocks_io(self):
        body = self.power.split("IOReturn Ath10kPCIDevice::controlPMTeardown", 1)[1].split("bool Ath10kPCIDevice::preparePowerTeardown", 1)[0]
        self.assertIn("self->_pmStopping = true", body)
        self.assertIn("OSBitOrAtomic(3, &self->_powerIOBlock)", body)

    def test_irq_filter_counter_increment_remains_atomic(self):
        self.assertIn("OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_irqObservedCount))", self.device)
        self.assertIn("OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_irqObservedCount))", self.runtime)

    def test_audit_does_not_claim_atomic_property_snapshot(self):
        self.assertIn("not an atomic multi-property snapshot", self.doc)
        self.assertIn("snapshot sequence", self.doc)


if __name__ == "__main__":
    unittest.main()
