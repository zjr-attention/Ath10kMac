import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("analyze_intx", ROOT / "scripts/analyze-intx.py")
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class IntxAnalysisTests(unittest.TestCase):
    def record(self, sample, counters, **status):
        values = {
            "Ath10kIRQMode": "INTx",
            "Ath10kRuntimeIRQMetadataValid": True,
            "Ath10kRuntimeIRQAutoDisable": True,
            "Ath10kRuntimeIRQProviderTypeName": "level",
            "Ath10kRuntimeIRQProviderType": 1,
            **{key: 0 for key in MODULE.COUNTERS},
            **{key: value for key, value in zip(MODULE.COUNTERS, counters)},
            "Ath10kDiagnosticGeneration": 1,
            **status,
        }
        return {"sample": sample, "values": values}

    def test_counter_deltas_and_status_transitions(self):
        records = [
            self.record(1, [10, 0, 0, 0, 2, 5, 7, 0], Ath10kRuntimeIRQArmed=True),
            self.record(2, [13, 0, 0, 0, 3, 6, 9, 1], Ath10kRuntimeIRQArmed=False),
            self.record(3, [15, 0, 0, 0, 3, 6, 12, 1], Ath10kRuntimeIRQArmed=True),
        ]
        report = MODULE.analyze(records)
        totals = report["observed"]["counter_delta_totals"]
        self.assertEqual(totals[MODULE.COUNTERS[0]], 5)
        self.assertEqual(totals[MODULE.COUNTERS[1]], 0)
        self.assertEqual(totals[MODULE.COUNTERS[4]], 1)
        self.assertEqual(totals[MODULE.COUNTERS[7]], 1)
        self.assertEqual(len(report["observed"]["status_transitions"]), 2)
        self.assertTrue(any("mask failures" in item for item in report["findings"]))

    def test_32_bit_counter_wrap_candidate_is_not_promoted_to_total(self):
        old = self.record(1, [0xFFFFFFFE, 0, 0, 0, 0, 0, 0, 0])
        new = self.record(2, [1, 0, 0, 0, 0, 0, 0, 0])
        report = MODULE.analyze([old, new])
        key = MODULE.COUNTERS[0]
        self.assertEqual(report["observed"]["intervals"][0]["counter_deltas"][key], 3)
        self.assertIsNone(report["observed"]["counter_delta_totals"][key])
        self.assertTrue(any("cannot distinguish counter wrap" in x for x in report["interpretation_cautions"]))

    def test_missing_counter_does_not_report_partial_total_as_complete(self):
        old = self.record(1, [1, 1, 1, 1, 1, 1, 1, 1])
        new = self.record(2, [2, 2, 2, 2, 2, 2, 2, 2])
        newer = self.record(3, [3, 3, 3, 3, 3, 3, 3, 3])
        del newer["values"][MODULE.COUNTERS[0]]
        report = MODULE.analyze([old, new, newer])
        self.assertIsNone(report["observed"]["counter_delta_totals"][MODULE.COUNTERS[0]])

    def test_missing_status_is_not_interpreted_as_false(self):
        report = MODULE.analyze([self.record(1, [0, 0, 0, 0, 0, 0, 0, 0]), self.record(2, [0, 0, 0, 0, 0, 0, 0, 0])])
        self.assertEqual(report["observed"]["status_transitions"], [])

    def test_provider_mismatch_is_reported_without_rewriting_mode(self):
        record = self.record(1, [0, 0, 0, 0, 0, 0, 0, 0])
        record["values"]["Ath10kRuntimeIRQProviderTypeName"] = "pci-messaged"
        report = MODULE.analyze([record])
        self.assertEqual(report["observed"]["irq_mode"], "INTx")
        self.assertTrue(any("disagree" in item for item in report["findings"]))

    def test_jsonl_loader_rejects_malformed_records(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bad.jsonl"
            path.write_text(json.dumps({"sample": 1}) + "\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "values object"):
                MODULE.load_records(path)

    def test_markdown_report_is_conservative(self):
        report = MODULE.analyze([self.record(1, [0, 0, 0, 0, 0, 0, 0, 0])])
        rendered = MODULE.render_markdown(report)
        self.assertIn("Interpretation limits", rendered)
        self.assertIn("physical shared line", rendered)

    def test_single_sample_counter_totals_are_unknown(self):
        record = self.record(1, [12, 3, 4, 5, 6, 7, 8, 9])
        report = MODULE.analyze([record])
        totals = report["observed"]["counter_delta_totals"]
        self.assertEqual(set(totals), set(MODULE.COUNTERS))
        self.assertTrue(all(value is None for value in totals.values()))
        self.assertIn("unknown", MODULE.render_markdown(report).lower())

    def test_valid_zero_delta_remains_zero(self):
        old = self.record(1, [7, 2, 3, 4, 5, 6, 7, 8])
        new = self.record(2, [7, 2, 3, 4, 5, 6, 7, 8])
        totals = MODULE.analyze([old, new])["observed"]["counter_delta_totals"]
        self.assertTrue(all(value == 0 for value in totals.values()))

    def test_counter_decrease_keeps_modular_candidate_but_withholds_total(self):
        old = self.record(1, [0xFFFFFFFE, 10, 10, 10, 10, 10, 10, 10])
        new = self.record(2, [1, 11, 11, 11, 11, 11, 11, 11])
        report = MODULE.analyze([old, new])
        observed = report["observed"]
        key = MODULE.COUNTERS[0]
        self.assertEqual(observed["intervals"][0]["counter_deltas"][key], 3)
        self.assertEqual(observed["intervals"][0]["counter_delta_status"][key], "wrap_or_reset_ambiguous")
        self.assertIsNone(observed["counter_delta_totals"][key])
        self.assertIn(key, observed["counter_totals_ambiguous_due_to_decrease"])

    def test_counter_reset_like_drop_is_not_assumed_to_be_wrap(self):
        old = self.record(1, [1000, 0, 0, 0, 0, 0, 0, 0])
        new = self.record(2, [2, 0, 0, 0, 0, 0, 0, 0])
        report = MODULE.analyze([old, new])
        self.assertIsNone(report["observed"]["counter_delta_totals"][MODULE.COUNTERS[0]])

    def test_ambiguous_interval_invalidates_entire_counter_total(self):
        records = [
            self.record(1, [10, 0, 0, 0, 0, 0, 0, 0]),
            self.record(2, [12, 0, 0, 0, 0, 0, 0, 0]),
            self.record(3, [1, 0, 0, 0, 0, 0, 0, 0]),
            self.record(4, [3, 0, 0, 0, 0, 0, 0, 0]),
        ]
        totals = MODULE.analyze(records)["observed"]["counter_delta_totals"]
        self.assertIsNone(totals[MODULE.COUNTERS[0]])
        self.assertEqual(totals[MODULE.COUNTERS[1]], 0)

    def test_same_generation_allows_trusted_counter_totals(self):
        old = self.record(1, [10, 1, 2, 3, 4], Ath10kDiagnosticGeneration=41)
        new = self.record(2, [13, 2, 4, 6, 8], Ath10kDiagnosticGeneration=41)
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["diagnostic_generation_tracking"], "available")
        self.assertEqual(observed["counter_delta_totals"][MODULE.COUNTERS[0]], 3)
        self.assertEqual(observed["diagnostic_generation_segments"][0]["generation"], 41)

    def test_generation_change_splits_capture_and_withholds_global_totals(self):
        records = [
            self.record(1, [10, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41),
            self.record(2, [15, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41),
            self.record(3, [1, 0, 0, 0, 0], Ath10kDiagnosticGeneration=42),
            self.record(4, [4, 0, 0, 0, 0], Ath10kDiagnosticGeneration=42),
        ]
        observed = MODULE.analyze(records)["observed"]
        key = MODULE.COUNTERS[0]
        self.assertIsNone(observed["counter_delta_totals"][key])
        self.assertEqual(observed["intervals"][1]["generation_status"], "changed")
        self.assertEqual(observed["intervals"][1]["counter_delta_status"][key], "generation_boundary")
        self.assertEqual([x["counter_delta_totals"][key] for x in observed["diagnostic_generation_segments"]], [5, 3])

    def test_counter_drop_inside_same_generation_remains_ambiguous(self):
        records = [
            self.record(1, [100, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41),
            self.record(2, [2, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41),
        ]
        observed = MODULE.analyze(records)["observed"]
        self.assertIsNone(observed["counter_delta_totals"][MODULE.COUNTERS[0]])
        self.assertIsNone(observed["diagnostic_generation_segments"][0]["counter_delta_totals"][MODULE.COUNTERS[0]])

    def test_incomplete_generation_metadata_disables_cross_sample_totals(self):
        records = [
            self.record(1, [10, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41),
            self.record(2, [12, 0, 0, 0, 0]),
        ]
        records[1]["values"].pop("Ath10kDiagnosticGeneration")
        observed = MODULE.analyze(records)["observed"]
        self.assertEqual(observed["diagnostic_generation_tracking"], "incomplete")
        self.assertTrue(all(value is None for value in observed["counter_delta_totals"].values()))

    def test_legacy_capture_without_generation_withholds_cross_sample_totals(self):
        records = [self.record(1, [10, 0, 0, 0, 0]), self.record(2, [12, 0, 0, 0, 0])]
        for record in records:
            record["values"].pop("Ath10kDiagnosticGeneration")
        report = MODULE.analyze(records)
        observed = report["observed"]
        key = MODULE.COUNTERS[0]
        self.assertEqual(observed["diagnostic_generation_tracking"], "unavailable")
        self.assertIsNone(observed["counter_delta_totals"][key])
        self.assertEqual(observed["intervals"][0]["counter_delta_status"][key], "driver_identity_unknown")
        self.assertTrue(any("Driver-object continuity is unknown" in item for item in report["findings"]))

    def with_snapshot(self, record, before, after):
        record["values"]["Ath10kDiagnosticSnapshotSequenceBefore"] = before
        record["values"]["Ath10kDiagnosticSnapshotSequenceAfter"] = after
        return record

    def test_stable_even_snapshot_sequence_allows_counter_delta(self):
        old = self.with_snapshot(self.record(1, [10, 1, 2, 3, 4]), 8, 8)
        new = self.with_snapshot(self.record(2, [13, 2, 4, 6, 8]), 10, 10)
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["diagnostic_snapshot_tracking"], "available")
        self.assertEqual(observed["counter_delta_totals"][MODULE.COUNTERS[0]], 3)
        self.assertEqual(observed["intervals"][0]["snapshot_status"], "stable")

    def test_odd_snapshot_sequence_invalidates_adjacent_interval(self):
        old = self.with_snapshot(self.record(1, [10, 1, 2, 3, 4]), 8, 8)
        torn = self.with_snapshot(self.record(2, [13, 2, 4, 6, 8]), 9, 9)
        observed = MODULE.analyze([old, torn])["observed"]
        self.assertEqual(observed["intervals"][0]["snapshot_status"], "unstable_or_incomplete")
        self.assertTrue(all(value is None for value in observed["counter_delta_totals"].values()))

    def test_changed_sequence_during_property_read_invalidates_interval(self):
        old = self.with_snapshot(self.record(1, [10, 1, 2, 3, 4]), 8, 8)
        raced = self.with_snapshot(self.record(2, [13, 2, 4, 6, 8]), 10, 12)
        observed = MODULE.analyze([old, raced])["observed"]
        self.assertEqual(observed["diagnostic_snapshot_states"], ["stable", "unstable"])
        self.assertIsNone(observed["counter_delta_totals"][MODULE.COUNTERS[0]])

    def test_incomplete_snapshot_metadata_does_not_fall_back_to_legacy(self):
        old = self.with_snapshot(self.record(1, [10, 1, 2, 3, 4]), 8, 8)
        new = self.record(2, [13, 2, 4, 6, 8])
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["diagnostic_snapshot_tracking"], "incomplete_or_unstable")
        self.assertTrue(all(value is None for value in observed["counter_delta_totals"].values()))

    def test_snapshot_sequence_regression_is_not_treated_as_wrap(self):
        old = self.with_snapshot(self.record(1, [10, 1, 2, 3, 4]), 20, 20)
        new = self.with_snapshot(self.record(2, [13, 2, 4, 6, 8]), 18, 18)
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["intervals"][0]["snapshot_status"], "sequence_regressed")
        self.assertIsNone(observed["counter_delta_totals"][MODULE.COUNTERS[0]])

    def test_legacy_capture_without_snapshot_sequence_requires_generation(self):
        old = self.record(1, [10, 1, 2, 3, 4])
        new = self.record(2, [13, 2, 4, 6, 8])
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["diagnostic_snapshot_tracking"], "unavailable")
        self.assertEqual(observed["counter_delta_totals"][MODULE.COUNTERS[0]], 3)

    def test_provider_registry_id_does_not_substitute_for_driver_generation(self):
        old = self.record(1, [10, 0, 0, 0, 0], Ath10kPMDriverGeneration=0x1234)
        new = self.record(2, [13, 0, 0, 0, 0], Ath10kPMDriverGeneration=0x1234)
        for record in (old, new):
            record["values"].pop("Ath10kDiagnosticGeneration")
        observed = MODULE.analyze([old, new])["observed"]
        key = MODULE.COUNTERS[0]
        self.assertEqual(observed["diagnostic_generation_tracking"], "unavailable")
        self.assertEqual(observed["intervals"][0]["counter_delta_status"][key], "driver_identity_unknown")
        self.assertIsNone(observed["counter_delta_totals"][key])

    def test_same_counter_epoch_without_generation_does_not_establish_object_continuity(self):
        old = self.record(1, [10, 1, 2, 3, 4], Ath10kDiagnosticCounterEpoch=7)
        new = self.record(2, [13, 2, 4, 6, 8], Ath10kDiagnosticCounterEpoch=7)
        for record in (old, new):
            record["values"].pop("Ath10kDiagnosticGeneration")
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["diagnostic_counter_epoch_tracking"], "available")
        self.assertIsNone(observed["counter_delta_totals"][MODULE.COUNTERS[0]])

    def test_same_counter_epoch_allows_trusted_totals(self):
        old = self.record(1, [10, 1, 2, 3, 4], Ath10kDiagnosticCounterEpoch=7)
        new = self.record(2, [13, 2, 4, 6, 8], Ath10kDiagnosticCounterEpoch=7)
        observed = MODULE.analyze([old, new])["observed"]
        self.assertEqual(observed["diagnostic_counter_epoch_tracking"], "available")
        self.assertEqual(observed["counter_delta_totals"][MODULE.COUNTERS[0]], 3)
        self.assertEqual(observed["diagnostic_counter_epoch_segments"][0]["counter_epoch"], 7)

    def test_counter_epoch_change_splits_window_and_withholds_global_total(self):
        records = [
            self.record(1, [10, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41, Ath10kDiagnosticCounterEpoch=7),
            self.record(2, [15, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41, Ath10kDiagnosticCounterEpoch=7),
            self.record(3, [1, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41, Ath10kDiagnosticCounterEpoch=8),
            self.record(4, [4, 0, 0, 0, 0], Ath10kDiagnosticGeneration=41, Ath10kDiagnosticCounterEpoch=8),
        ]
        observed = MODULE.analyze(records)["observed"]
        key = MODULE.COUNTERS[0]
        self.assertIsNone(observed["counter_delta_totals"][key])
        self.assertEqual(observed["intervals"][1]["counter_delta_status"][key], "counter_epoch_boundary")
        self.assertEqual([item["counter_delta_totals"][key] for item in observed["diagnostic_counter_epoch_segments"]], [5, 3])

    def test_incomplete_counter_epoch_metadata_withholds_totals(self):
        records = [
            self.record(1, [10, 0, 0, 0, 0], Ath10kDiagnosticCounterEpoch=7),
            self.record(2, [12, 0, 0, 0, 0]),
        ]
        observed = MODULE.analyze(records)["observed"]
        self.assertEqual(observed["diagnostic_counter_epoch_tracking"], "incomplete")
        self.assertTrue(all(value is None for value in observed["counter_delta_totals"].values()))

    def test_counter_epoch_decrease_is_reported_as_discontinuity(self):
        records = [
            self.record(1, [10, 0, 0, 0, 0], Ath10kDiagnosticCounterEpoch=9),
            self.record(2, [12, 0, 0, 0, 0], Ath10kDiagnosticCounterEpoch=8),
        ]
        observed = MODULE.analyze(records)["observed"]
        self.assertEqual(observed["intervals"][0]["counter_epoch_status"], "regressed")
        self.assertTrue(any("Counter epoch regressed" in item for item in MODULE.analyze(records)["findings"]))
        self.assertTrue(all(value is None for value in observed["counter_delta_totals"].values()))

    def test_current_irq_observed_counter_reset_is_explicitly_audited(self):
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        self.assertIn("_irqObservedCount = 0", device)
        self.assertIn('"Ath10kIRQObservedCount"', device)
        self.assertNotIn('"Ath10kDiagnosticCounterEpoch"', device)


if __name__ == "__main__":
    unittest.main()
