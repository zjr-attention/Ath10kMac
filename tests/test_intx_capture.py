import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("capture_intx", ROOT / "scripts/capture-intx.py")
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class IntxCaptureTests(unittest.TestCase):
    def test_extracts_only_allowlisted_properties(self):
        raw = '''
          | "Ath10kIRQMode" = "INTx"
          | "Ath10kINTxOwnedCount" = 17
          | "Ath10kINTxMaskFailureCount" = 0x2
          | "UnrelatedSerialNumber" = "do-not-copy"
          | "Ath10kWMIRuntimeActive" = Yes
        '''
        values = MODULE.parse_ioreg(raw)
        self.assertEqual(values["Ath10kIRQMode"], "INTx")
        self.assertEqual(values["Ath10kINTxOwnedCount"], 17)
        self.assertEqual(values["Ath10kINTxMaskFailureCount"], 2)
        self.assertIs(values["Ath10kWMIRuntimeActive"], True)
        self.assertNotIn("UnrelatedSerialNumber", values)

    def test_ignores_non_allowlisted_ath10k_properties(self):
        values = MODULE.parse_ioreg('"Ath10kSecretLikeProperty" = "x"')
        self.assertEqual(values, {})

    def test_rejects_duplicate_allowlisted_property(self):
        raw = '\n'.join([
            '"Ath10kIRQMode" = "INTx"',
            '"Ath10kIRQMode" = "MSI"',
        ])
        with self.assertRaisesRegex(ValueError, "duplicate allowlisted IORegistry property: Ath10kIRQMode"):
            MODULE.parse_ioreg(raw)

    def test_ignores_duplicate_non_allowlisted_properties(self):
        raw = '\n'.join([
            '"Ath10kUnrelatedProperty" = 1',
            '"Ath10kUnrelatedProperty" = 2',
        ])
        self.assertEqual(MODULE.parse_ioreg(raw), {})

    def test_device_class_marker_counts_distinct_instances(self):
        raw = "\n".join([
            "+-o Ath10kPCIDevice <class Ath10kPCIDevice, id 0x1>",
            "+-o Ath10kPCIDevice <class Ath10kPCIDevice, id 0x2>",
        ])
        self.assertEqual(len(MODULE.DEVICE_CLASS_RE.findall(raw)), 2)

    def test_snapshot_rejects_multiple_matching_devices(self):
        raw = "\n".join([
            "+-o Ath10kPCIDevice <class Ath10kPCIDevice, id 0x1>",
            "+-o Ath10kPCIDevice <class Ath10kPCIDevice, id 0x2>",
        ])
        with patch.object(MODULE.subprocess, "check_output", return_value=raw):
            with self.assertRaisesRegex(RuntimeError, "expected exactly one Ath10kPCIDevice.*found 2"):
                MODULE.snapshot()

    def test_snapshot_rejects_no_matching_device(self):
        raw = '+-o SomeOtherService <class SomeOtherService, id 0x1>'
        with patch.object(MODULE.subprocess, "check_output", return_value=raw):
            with self.assertRaisesRegex(RuntimeError, "expected exactly one Ath10kPCIDevice.*found 0"):
                MODULE.snapshot()

    def test_snapshot_rejects_duplicate_property_in_single_device(self):
        raw = ["+-o Ath10kPCIDevice <class Ath10kPCIDevice, id 0x1>"]
        raw.extend(f'  | "{key}" = 0' for key in MODULE.COUNTERS)
        raw.append('  | "Ath10kIRQMode" = "INTx"')
        raw.append('  | "Ath10kIRQMode" = "MSI"')
        with patch.object(MODULE.subprocess, "check_output", return_value="\n".join(raw)):
            with self.assertRaisesRegex(RuntimeError, "duplicate allowlisted IORegistry property"):
                MODULE.snapshot()


    def test_captures_runtime_irq_provider_metadata(self):
        raw = '''
          | "Ath10kRuntimeIRQMetadataValid" = Yes
          | "Ath10kRuntimeIRQAutoDisable" = No
          | "Ath10kRuntimeIRQProviderType" = 1
          | "Ath10kRuntimeIRQProviderTypeName" = "level"
          | "Ath10kRuntimeIRQEventSourcePresent" = Yes
        '''
        values = MODULE.parse_ioreg(raw)
        self.assertIs(values["Ath10kRuntimeIRQMetadataValid"], True)
        self.assertIs(values["Ath10kRuntimeIRQAutoDisable"], False)
        self.assertEqual(values["Ath10kRuntimeIRQProviderType"], 1)
        self.assertEqual(values["Ath10kRuntimeIRQProviderTypeName"], "level")
        self.assertIs(values["Ath10kRuntimeIRQEventSourcePresent"], True)
        msi = MODULE.parse_ioreg('"Ath10kRuntimeIRQProviderType" = 0x10000')
        self.assertEqual(msi["Ath10kRuntimeIRQProviderType"], 0x10000)

    def test_captures_optional_diagnostic_continuity_metadata(self):
        raw = '\n'.join([
            '"Ath10kDiagnosticGeneration" = 41',
            '"Ath10kDiagnosticSnapshotSequenceBefore" = 8',
            '"Ath10kDiagnosticSnapshotSequenceAfter" = 8',
            '"Ath10kDiagnosticCounterEpoch" = 7',
        ])
        values = MODULE.parse_ioreg(raw)
        self.assertEqual(values["Ath10kDiagnosticGeneration"], 41)
        self.assertEqual(values["Ath10kDiagnosticSnapshotSequenceBefore"], 8)
        self.assertEqual(values["Ath10kDiagnosticSnapshotSequenceAfter"], 8)
        self.assertEqual(values["Ath10kDiagnosticCounterEpoch"], 7)

    def test_optional_metadata_remains_optional_for_legacy_producers(self):
        raw = '"Ath10kINTxOwnedCount" = 3'
        values = MODULE.parse_ioreg(raw)
        self.assertEqual(values["Ath10kINTxOwnedCount"], 3)
        self.assertNotIn("Ath10kDiagnosticGeneration", values)

    def test_counter_allowlist_contains_all_eight_intx_counters(self):
        self.assertEqual(len(MODULE.COUNTERS), 8)
        self.assertEqual(len(set(MODULE.COUNTERS)), 8)


if __name__ == "__main__":
    unittest.main()
