import importlib.util
import struct
import unittest
from pathlib import Path

spec = importlib.util.spec_from_file_location("pm_trace", Path(__file__).resolve().parents[1] / "scripts/pm-trace.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


class TraceDecoderTests(unittest.TestCase):
    def test_snapshot_and_raw_message(self):
        data = struct.pack("<Q6I", 123, 1, 4, 2, 0xFFFFFFFF, 2, 0) + struct.pack(
            "<Q6I", 124, 2, 11, 0xE0000340, 32, 0, 0
        )
        lines = mod.decode(data)
        self.assertIn("AfterPMInit", lines[0])
        self.assertIn("self-state=unknown provider-state=2", lines[0])
        self.assertIn("PriorityRoot: a=0xe0000340", lines[1])

    def test_invalid_and_future_records(self):
        for data in (b"", b"abc", b"\0" * 1056, struct.pack("<Q6I", 0, 1, 1, 0, 0, 0, 1)):
            with self.assertRaises(ValueError):
                mod.decode(data)
        self.assertIn("Unknown(99)", mod.decode(struct.pack("<Q6I", 0, 1, 99, 0, 0, 0, 0))[0])

    def test_startup_milestones_and_policy_result(self):
        data = (
            struct.pack("<Q6I", 1, 1, 10, 0xE00002C7, 0, 0, 0)
            + struct.pack("<Q6I", 2, 4, 24, 2, 0xFFFFFFFF, 2, 0)
            + struct.pack("<Q6I", 3, 8, 25, 3, 1, 2, 0)
        )
        lines = mod.decode(data)
        self.assertIn("unsupported", lines[0])
        self.assertIn("AfterRegisterRequest", lines[1])
        self.assertIn("self-state=unknown", lines[1])
        self.assertIn("AfterInitialRequest", lines[2])

    def test_initial_on_sample(self):
        line = mod.decode(struct.pack("<Q6I", 1, 1, 26, 3, 1, 2, 0))[0]
        self.assertIn("InitialOnSample", line)
        self.assertIn("property-self=True property-provider=True self-state=1 provider-state=2", line)

    def test_registry_property_not_nested_class_count(self):
        self.assertIsNone(mod.PROPERTY.match(' | "IOKitDiagnostics" = {"Ath10kPMProviderObserver"=1,"Other"=0}'))
        self.assertEqual(
            mod.PROPERTY.match(' | | "Ath10kPMStartupHistory" = <abcd>').groups(), ("Ath10kPMStartupHistory", "<abcd>")
        )
        self.assertIn("18446744073709551615", mod.UNKNOWN_STATES)

    def test_sleep_message_names(self):
        for msg, name in (
            (0xE0000270, "kIOMessageCanSystemSleep"),
            (0xE0000280, "kIOMessageSystemWillSleep"),
            (0xE0000300, "kIOMessageSystemHasPoweredOn"),
        ):
            self.assertIn(name, mod.decode(struct.pack("<Q6I", 0, 1, 12, msg, 0, 0, 0))[0])
