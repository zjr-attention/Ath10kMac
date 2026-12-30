from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


class R08UIntxCounterContractTests(unittest.TestCase):
    def setUp(self):
        self.header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        self.runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        self.device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        self.power = (ROOT / "src/runtime/Ath10kPower.cpp").read_text()
        self.fields = [
            "_runtimeIRQIntxCauseReadFailureCount",
            "_runtimeIRQIntxCauseDeferredCount",
            "_runtimeIRQIntxCauseDeniedCount",
            "_runtimeIRQIntxCauseFaultCount",
            "_runtimeIRQIntxCauseAllOnesCount",
            "_runtimeIRQIntxNotOursCount",
            "_runtimeIRQIntxOwnedCount",
            "_runtimeIRQIntxMaskFailureCount",
        ]

    def test_eight_intx_fields_are_volatile_uint32_and_initialized_once(self):
        for field in self.fields:
            declaration = re.findall(rf"volatile UInt32 {re.escape(field)}\s*=\s*0\s*;", self.header)
            self.assertEqual(len(declaration), 1, field)

    def test_each_intx_field_has_one_osatomic_increment_in_runtime_filter(self):
        body = self.runtime.split("bool Ath10kPCIDevice::runtimeIRQFilter(", 1)[1].split(
            "const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1
        )[0]
        self.assertIn("IOSimpleLockLockDisableInterrupt(self->_runtimeIRQLock)", body)
        for field in self.fields:
            expression = f"OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->{field}))"
            self.assertEqual(body.count(expression), 1, field)
            self.assertEqual(self.runtime.count(expression), 1, field)

    def test_no_explicit_reset_or_non_filter_production_writer_for_intx_fields(self):
        sources = [
            p.read_text()
            for p in (ROOT / "src").rglob("*")
            if p.is_file() and p.suffix in {".cpp", ".hpp", ".h"}
        ]
        joined = "\n".join(sources)
        header_path = ROOT / "src/kext/Ath10kPCIDevice.hpp"
        non_header = "\n".join(
            p.read_text()
            for p in (ROOT / "src").rglob("*")
            if p.is_file() and p != header_path and p.suffix in {".cpp", ".hpp", ".h"}
        )
        for field in self.fields:
            # Only the filter's atomic increment and the publisher's read may
            # mention each field in production C++; no assignment/reset exists.
            self.assertEqual(joined.count(f"OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->{field}))"), 1)
            self.assertNotRegex(non_header, rf"(?m)^\s*{re.escape(field)}\s*=")

    def test_publisher_captures_all_counters_under_writer_lock_then_publishes_unlocked(self):
        publisher = self.device.split("void Ath10kPCIDevice::publishWMIRuntimeProperties()", 1)[1].split(
            "\n}", 1
        )[0]
        lock_begin = publisher.index("IOSimpleLockLockDisableInterrupt(_runtimeIRQLock)")
        lock_end = publisher.index("IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state)")
        first_property = publisher.index('setProperty("Ath10kINTxCauseReadFailureCount"')
        self.assertLess(lock_begin, lock_end)
        self.assertLess(lock_end, first_property)
        locked_snapshot = publisher[lock_begin:lock_end]
        for field in self.fields:
            self.assertEqual(locked_snapshot.count(field), 1, field)
            self.assertEqual(publisher.count(field), 2, field)  # locked snapshot + pre-arm fallback
        self.assertEqual(publisher.count('setProperty("Ath10kINTx'), 8)
        self.assertIn("if (_runtimeIRQLock)", publisher)
        self.assertIn("Before IRQ-lock allocation", publisher)

    def test_all_known_publisher_call_sites_remain_visible(self):
        self.assertGreaterEqual(self.runtime.count("publishWMIRuntimeProperties();"), 1)
        self.assertGreaterEqual(self.device.count("publishWMIRuntimeProperties();"), 2)
        self.assertGreaterEqual(self.power.count("publishWMIRuntimeProperties();"), 1)

    def test_aggregate_irq_observed_counter_remains_separate_and_resettable(self):
        self.assertIn("_irqObservedCount = 0;", self.device.split(
            "bool Ath10kPCIDevice::prepareIRQParity()", 1
        )[1].split("\n}", 1)[0])
        raw_handler = self.device.split("void Ath10kPCIDevice::interruptHandler(", 1)[1].split("\nbool Ath10kPCIDevice::prepareIRQParity()", 1)[0]
        self.assertIn("OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&context->observedCount))", raw_handler)
        self.assertNotIn("Ath10kPCIDevice", raw_handler)
        self.assertIn("OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_irqObservedCount))", self.runtime)
        self.assertIn("rawIRQCount", self.device)
        self.assertIn("registerInterrupt(msi, _irqCallbackContext", self.device)
        self.assertIn("registerInterrupt(legacy, _irqCallbackContext", self.device)
        self.assertIn("_irqCallbackContextEverRegistered", self.device)
        self.assertIn("Intentional bounded leak", self.device)
        self.assertNotIn("_irqObservedCount", " ".join(self.fields))
