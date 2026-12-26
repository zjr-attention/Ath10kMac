#!/usr/bin/env python3
"""Analyze JSONL snapshots produced by capture-intx.py; never infer physical IRQ line state."""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

COUNTERS = (
    "Ath10kINTxCauseReadFailureCount",
    "Ath10kINTxCauseDeferredCount",
    "Ath10kINTxCauseDeniedCount",
    "Ath10kINTxCauseFaultCount",
    "Ath10kINTxCauseAllOnesCount",
    "Ath10kINTxNotOursCount",
    "Ath10kINTxOwnedCount",
    "Ath10kINTxMaskFailureCount",
)
STATUS = (
    "Ath10kRuntimeIRQEventSourcePresent",
    "Ath10kRuntimeIRQArmed",
    "Ath10kRuntimeIRQMaskFailed",
    "Ath10kRuntimeInterruptsEnabled",
    "Ath10kWMIRuntimeActive",
    "Ath10kWMIRuntimePrepared",
    "Ath10kRebootRequired",
)
CONTEXT = (
    "Ath10kIRQMode",
    "Ath10kIRQType",
    "Ath10kIRQIndex",
    "Ath10kRuntimeIRQMetadataValid",
    "Ath10kRuntimeIRQAutoDisable",
    "Ath10kRuntimeIRQProviderType",
    "Ath10kRuntimeIRQProviderTypeName",
    "Ath10kDiagnosticGeneration",
    "Ath10kDiagnosticSnapshotSequenceBefore",
    "Ath10kDiagnosticSnapshotSequenceAfter",
    "Ath10kDiagnosticCounterEpoch",
)


def load_records(path: Path) -> list[dict[str, Any]]:
    records: list[dict[str, Any]] = []
    with path.open(encoding="utf-8") as stream:
        for line_no, line in enumerate(stream, 1):
            if not line.strip():
                continue
            try:
                item = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(f"line {line_no}: invalid JSON: {exc.msg}") from exc
            if not isinstance(item, dict) or not isinstance(item.get("values"), dict):
                raise ValueError(f"line {line_no}: expected an object with a values object")
            records.append(item)
    if not records:
        raise ValueError("input contains no JSONL snapshots")
    return records


def _counter_delta(old: Any, new: Any) -> int | None:
    if isinstance(old, bool) or isinstance(new, bool):
        return None
    if not isinstance(old, int) or not isinstance(new, int):
        return None
    if old < 0 or new < 0 or old > 0xFFFFFFFF or new > 0xFFFFFFFF:
        return None
    return (new - old) & 0xFFFFFFFF


def _valid_generation(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and 0 < value <= 0xFFFFFFFFFFFFFFFF


def _valid_counter_epoch(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and 0 < value <= 0xFFFFFFFFFFFFFFFF


def _snapshot_state(values: dict[str, Any]) -> tuple[str, int | None]:
    before = values.get("Ath10kDiagnosticSnapshotSequenceBefore")
    after = values.get("Ath10kDiagnosticSnapshotSequenceAfter")
    if before is None and after is None:
        return "unavailable", None
    valid = all(
        isinstance(value, int) and not isinstance(value, bool)
        and 0 <= value <= 0xFFFFFFFFFFFFFFFF
        for value in (before, after)
    )
    if not valid:
        return "incomplete", None
    if before != after or before & 1:
        return "unstable", None
    return "stable", before


def _totals_from_intervals(intervals: list[dict[str, Any]]) -> dict[str, int | None]:
    totals: dict[str, int | None] = {}
    for key in COUNTERS:
        values: list[int] = []
        complete = bool(intervals)
        for interval in intervals:
            delta = interval["counter_deltas"].get(key)
            status = interval["counter_delta_status"].get(key)
            if delta is None or status != "measured":
                complete = False
            else:
                values.append(delta)
        totals[key] = sum(values) if complete else None
    return totals


def analyze(records: list[dict[str, Any]]) -> dict[str, Any]:
    first, last = records[0]["values"], records[-1]["values"]
    generation_values = [record["values"].get("Ath10kDiagnosticGeneration") for record in records]
    counter_epoch_values = [record["values"].get("Ath10kDiagnosticCounterEpoch") for record in records]
    snapshot_states = [_snapshot_state(record["values"]) for record in records]
    snapshot_tracking = (
        "unavailable" if all(state == "unavailable" for state, _ in snapshot_states)
        else "available" if all(state == "stable" for state, _ in snapshot_states)
        else "incomplete_or_unstable"
    )
    generation_tracking = (
        "unavailable" if all(value is None for value in generation_values)
        else "available" if all(_valid_generation(value) for value in generation_values)
        else "incomplete"
    )
    counter_epoch_tracking = (
        "unavailable" if all(value is None for value in counter_epoch_values)
        else "available" if all(_valid_counter_epoch(value) for value in counter_epoch_values)
        else "incomplete"
    )
    deltas: dict[str, list[int]] = {key: [] for key in COUNTERS}
    intervals: list[dict[str, Any]] = []
    transitions: list[dict[str, Any]] = []
    context_changes: list[dict[str, Any]] = []

    for index, record in enumerate(records):
        values = record["values"]
        if index == 0:
            continue
        previous_record = records[index - 1]
        previous = previous_record["values"]
        old_generation = previous.get("Ath10kDiagnosticGeneration")
        new_generation = values.get("Ath10kDiagnosticGeneration")
        old_counter_epoch = previous.get("Ath10kDiagnosticCounterEpoch")
        new_counter_epoch = values.get("Ath10kDiagnosticCounterEpoch")
        if generation_tracking == "available":
            generation_status = "same" if old_generation == new_generation else "changed"
        elif generation_tracking == "incomplete" and (old_generation is not None or new_generation is not None):
            generation_status = "unavailable"
        else:
            generation_status = "not_published"
        if counter_epoch_tracking == "available":
            counter_epoch_status = (
                "same" if old_counter_epoch == new_counter_epoch
                else "regressed" if new_counter_epoch < old_counter_epoch
                else "changed"
            )
        elif counter_epoch_tracking == "incomplete" and (old_counter_epoch is not None or new_counter_epoch is not None):
            counter_epoch_status = "unavailable"
        else:
            counter_epoch_status = "not_published"
        interval: dict[str, Any] = {
            "from_sample": previous_record.get("sample", index),
            "to_sample": record.get("sample", index + 1),
            "generation_from": old_generation,
            "generation_to": new_generation,
            "generation_status": generation_status,
            "counter_epoch_from": old_counter_epoch,
            "counter_epoch_to": new_counter_epoch,
            "counter_epoch_status": counter_epoch_status,
            "counter_deltas": {},
        }
        interval["counter_delta_status"] = {}
        old_snapshot_status, old_sequence = snapshot_states[index - 1]
        new_snapshot_status, new_sequence = snapshot_states[index]
        interval_snapshot_status = "legacy_unverified"
        if snapshot_tracking != "unavailable":
            interval_snapshot_status = "stable" if old_snapshot_status == new_snapshot_status == "stable" else "unstable_or_incomplete"
            if interval_snapshot_status == "stable" and new_sequence < old_sequence:
                interval_snapshot_status = "sequence_regressed"
        interval["snapshot_status"] = interval_snapshot_status
        interval["snapshot_sequence_from"] = old_sequence
        interval["snapshot_sequence_to"] = new_sequence
        for key in COUNTERS:
            old_value, new_value = previous.get(key), values.get(key)
            if interval_snapshot_status in ("unstable_or_incomplete", "sequence_regressed"):
                interval["counter_deltas"][key] = None
                interval["counter_delta_status"][key] = "snapshot_unstable" if interval_snapshot_status == "unstable_or_incomplete" else "snapshot_sequence_regressed"
                continue
            if generation_status in ("changed", "unavailable", "not_published"):
                interval["counter_deltas"][key] = None
                interval["counter_delta_status"][key] = (
                    "generation_boundary" if generation_status == "changed"
                    else "driver_identity_unknown" if generation_status == "not_published"
                    else "generation_unknown"
                )
                continue
            if counter_epoch_status in ("changed", "unavailable", "regressed"):
                interval["counter_deltas"][key] = None
                interval["counter_delta_status"][key] = (
                    "counter_epoch_boundary" if counter_epoch_status == "changed"
                    else "counter_epoch_regressed" if counter_epoch_status == "regressed"
                    else "counter_epoch_unknown"
                )
                continue
            delta = _counter_delta(old_value, new_value)
            # A decrease is compatible with natural uint32 wrap, but it is
            # also compatible with a driver/device counter reset. Snapshots
            # alone cannot distinguish those cases, so keep the modular
            # candidate for diagnosis but do not promote it into a trusted total.
            ambiguous_decrease = (
                isinstance(old_value, int) and not isinstance(old_value, bool)
                and isinstance(new_value, int) and not isinstance(new_value, bool)
                and 0 <= old_value <= 0xFFFFFFFF and 0 <= new_value <= 0xFFFFFFFF
                and new_value < old_value
            )
            interval["counter_deltas"][key] = delta
            interval["counter_delta_status"][key] = (
                "wrap_or_reset_ambiguous" if ambiguous_decrease
                else "measured" if delta is not None else "unknown"
            )
            if delta is not None:
                deltas[key].append(delta)
        intervals.append(interval)

        for key in STATUS:
            before, after = previous.get(key), values.get(key)
            if isinstance(before, bool) and isinstance(after, bool) and before != after:
                transitions.append({
                    "sample": record.get("sample", index + 1),
                    "property": key,
                    "from": before,
                    "to": after,
                })
        for key in CONTEXT:
            before, after = previous.get(key), values.get(key)
            if before != after and (before is not None or after is not None):
                context_changes.append({
                    "sample": record.get("sample", index + 1),
                    "property": key,
                    "from": before,
                    "to": after,
                })

    mode = first.get("Ath10kIRQMode", first.get("Ath10kIRQType", "unknown"))
    provider_name = first.get("Ath10kRuntimeIRQProviderTypeName", "unknown")
    auto_disable = first.get("Ath10kRuntimeIRQAutoDisable")
    metadata_valid = first.get("Ath10kRuntimeIRQMetadataValid")

    expected_intervals = len(records) - 1
    totals = {}
    ambiguous_counters = []
    for key, values in deltas.items():
        has_ambiguous_decrease = any(
            item["counter_delta_status"].get(key) == "wrap_or_reset_ambiguous"
            for item in intervals
        )
        if has_ambiguous_decrease:
            ambiguous_counters.append(key)
        totals[key] = (
            sum(values)
            if expected_intervals > 0 and len(values) == expected_intervals and not has_ambiguous_decrease
            else None
        )

    generation_segments: list[dict[str, Any]] = []
    if generation_tracking == "available":
        segment_start = 0
        for index in range(1, len(records) + 1):
            if index == len(records) or generation_values[index] != generation_values[segment_start]:
                segment_intervals = intervals[segment_start:index - 1]
                generation_segments.append({
                    "generation": generation_values[segment_start],
                    "first_sample": records[segment_start].get("sample", segment_start + 1),
                    "last_sample": records[index - 1].get("sample", index),
                    "samples": index - segment_start,
                    "counter_delta_totals": _totals_from_intervals(segment_intervals),
                })
                segment_start = index
    counter_epoch_segments: list[dict[str, Any]] = []
    if counter_epoch_tracking == "available" and generation_tracking != "incomplete":
        segment_start = 0
        for index in range(1, len(records) + 1):
            if (index == len(records)
                    or counter_epoch_values[index] != counter_epoch_values[segment_start]
                    or (generation_tracking == "available" and generation_values[index] != generation_values[segment_start])):
                segment_intervals = intervals[segment_start:index - 1]
                counter_epoch_segments.append({
                    "counter_epoch": counter_epoch_values[segment_start],
                    "generation": generation_values[segment_start] if generation_tracking == "available" else None,
                    "first_sample": records[segment_start].get("sample", segment_start + 1),
                    "last_sample": records[index - 1].get("sample", index),
                    "samples": index - segment_start,
                    "counter_delta_totals": _totals_from_intervals(segment_intervals),
                })
                segment_start = index
    if generation_tracking == "incomplete" or counter_epoch_tracking == "incomplete":
        totals = {key: None for key in COUNTERS}
    elif ((generation_tracking == "available" and len(generation_segments) != 1)
          or (counter_epoch_tracking == "available" and len(counter_epoch_segments) != 1)):
        totals = {key: None for key in COUNTERS}
    elif counter_epoch_tracking == "available" and counter_epoch_segments:
        totals = dict(counter_epoch_segments[0]["counter_delta_totals"])
    elif generation_tracking == "available" and generation_segments:
        totals = dict(generation_segments[0]["counter_delta_totals"])

    snapshot_sequence_regressions = [
        item for item in intervals if item.get("snapshot_status") == "sequence_regressed"
    ]
    observed = {
        "irq_mode": mode,
        "provider_type_name": provider_name,
        "provider_type_raw": first.get("Ath10kRuntimeIRQProviderType"),
        "metadata_valid": metadata_valid,
        "event_source_auto_disable": auto_disable,
        "samples": len(records),
        "diagnostic_generation_tracking": generation_tracking,
        "diagnostic_generation_segments": generation_segments,
        "diagnostic_counter_epoch_tracking": counter_epoch_tracking,
        "diagnostic_counter_epoch_segments": counter_epoch_segments,
        "diagnostic_snapshot_tracking": snapshot_tracking,
        "diagnostic_snapshot_states": [state for state, _ in snapshot_states],
        "diagnostic_snapshot_sequence_regressions": snapshot_sequence_regressions,
        "counter_delta_totals": totals,
        "counter_totals_ambiguous_due_to_decrease": ambiguous_counters,
        "status_transitions": transitions,
        "context_changes": context_changes,
        "intervals": intervals,
    }

    cautions = [
        "Counter deltas are driver-observed events between snapshots, not a hardware interrupt trace.",
        "A modular 32-bit delta cannot distinguish counter wrap from a counter reset between samples; totals are withheld for counters that decrease.",
        "Diagnostic generations identify driver-object instances only when the producer guarantees uniqueness and non-reuse; they do not identify counter resets within one object.",
        "Without a published, trustworthy driver-object generation, cross-sample counter deltas are withheld: provider/IORegistry identity and counter epoch do not prove that both samples came from the same driver object.",
        "Counter epochs are useful only when the producer increments the epoch before or atomically with every reset of the covered counters; this analyzer does not create or verify that production property.",
        "A counter-epoch decrease is treated as a discontinuity, not as a wrap; epoch values must be nonzero, monotonic, and non-reused within the capture domain.",
        "A stable even snapshot sequence (equal before/after) detects a torn property-publication window only when the producer implements the documented odd/even protocol.",
        "Even a stable snapshot sequence does not make independently updated interrupt atomics a single-instant coherent sample; it only brackets the property publication batch.",
        "Snapshot sequence regression, odd sequence, mismatched before/after values, or incomplete metadata invalidates adjacent counter intervals.",
        "AutoDisable describes the IOKit event-source setting; it does not prove the physical shared line was deasserted.",
        "Provider type metadata does not establish edge replay, level retrigger, or interrupt-controller behavior.",
        "Missing properties mean unknown; they are not interpreted as false or zero.",
    ]
    findings: list[str] = []
    if mode == "INTx" and provider_name == "pci-messaged":
        findings.append("IRQ mode and provider type disagree (INTx vs pci-messaged); verify the captured provider/index and driver publication.")
    if generation_tracking == "unavailable":
        findings.append("Driver-object continuity is unknown because no diagnostic generation is published; cross-sample counter totals are withheld.")
    if counter_epoch_tracking == "incomplete":
        findings.append("Counter epoch metadata is incomplete; aggregate counter totals are withheld.")
    if any(item.get("counter_epoch_status") == "regressed" for item in intervals):
        findings.append("Counter epoch regressed; the epoch identity/order is not trustworthy, so aggregate totals are withheld.")
    if snapshot_tracking == "incomplete_or_unstable":
        findings.append("One or more diagnostic snapshots failed the even/equal sequence check; affected counter intervals are withheld.")
    if snapshot_sequence_regressions:
        findings.append("Diagnostic snapshot sequence regressed; affected counter intervals are withheld because reset/wrap cannot be distinguished.")
    if metadata_valid is not True:
        findings.append("Provider interrupt metadata was not confirmed in the first sample.")
    if auto_disable is None:
        findings.append("Event-source AutoDisable value is unavailable.")
    if totals["Ath10kINTxMaskFailureCount"] not in (None, 0):
        findings.append("One or more driver-observed INTx mask failures occurred during the capture window.")
    if totals["Ath10kINTxCauseReadFailureCount"] not in (None, 0):
        findings.append("One or more INTx cause-read failures occurred.")
    for key, label in (("Ath10kINTxCauseDeferredCount", "Deferred"),
                        ("Ath10kINTxCauseDeniedCount", "Denied"),
                        ("Ath10kINTxCauseFaultCount", "Fault")):
        if totals[key] not in (None, 0):
            findings.append(f"One or more INTx cause reads returned {label}.")
    if last.get("Ath10kRuntimeIRQArmed") is False:
        findings.append("The final sample reports Runtime IRQ not Armed.")
    if last.get("Ath10kRebootRequired") is True:
        findings.append("The final sample reports reboot required.")

    return {"observed": observed, "findings": findings, "interpretation_cautions": cautions}


def render_markdown(report: dict[str, Any]) -> str:
    observed = report["observed"]
    lines = [
        "# Ath10kMac IRQ capture analysis",
        "",
        "## Observed configuration",
        f"- IRQ mode: `{observed['irq_mode']}`",
        f"- Provider type: `{observed['provider_type_name']}` (raw `{observed['provider_type_raw']}`)",
        f"- Provider metadata valid: `{observed['metadata_valid']}`",
        f"- Event-source AutoDisable: `{observed['event_source_auto_disable']}`",
        f"- Samples: `{observed['samples']}`",
        f"- Diagnostic generation tracking: `{observed['diagnostic_generation_tracking']}`",
        f"- Diagnostic counter epoch tracking: `{observed['diagnostic_counter_epoch_tracking']}`",
        f"- Diagnostic snapshot tracking: `{observed['diagnostic_snapshot_tracking']}`",
        "",
        "## Counter increments",
    ]
    for key, value in observed["counter_delta_totals"].items():
        lines.append(f"- `{key}`: `{value if value is not None else 'unknown'}`")
    if observed["diagnostic_generation_tracking"] == "unavailable":
        lines += ["", "## Driver identity continuity", "- No trustworthy driver-object generation was published. Cross-sample counter totals are withheld; provider identity and counter epoch alone cannot establish that samples belong to the same driver object."]
    ambiguous = observed.get("counter_totals_ambiguous_due_to_decrease", [])
    if ambiguous:
        lines += ["", "## Counter discontinuities"]
        lines.append("- A counter decreased between samples. Its modular delta is shown per interval as a candidate only; the capture cannot distinguish natural wrap from reset, so its aggregate total is unknown.")
        lines.extend(f"- `{key}`" for key in ambiguous)
    snapshot_states = observed.get("diagnostic_snapshot_states", [])
    if snapshot_states and any(state != "stable" for state in snapshot_states):
        lines += ["", "## Snapshot consistency"]
        lines.append("- Snapshot sequence metadata is incomplete or unstable for at least one sample; adjacent counter intervals are not trusted.")
    if observed.get("diagnostic_snapshot_sequence_regressions"):
        lines += ["", "## Snapshot sequence discontinuities"]
        lines.append("- The snapshot sequence decreased between stable samples. This is treated as reset/wrap ambiguity, not as a valid publication order.")
    if any(item.get("counter_epoch_status") == "regressed" for item in observed.get("intervals", [])):
        lines += ["", "## Counter epoch discontinuities", "- Counter epoch decreased; no cross-discontinuity total is trusted."]
    epoch_segments = observed.get("diagnostic_counter_epoch_segments", [])
    if epoch_segments:
        lines += ["", "## Diagnostic counter epoch segments"]
        for segment in epoch_segments:
            lines.append(f"- Counter epoch `{segment['counter_epoch']}` (generation `{segment['generation']}`): samples `{segment['first_sample']}`–`{segment['last_sample']}`.")
            for key, value in segment["counter_delta_totals"].items():
                lines.append(f"  - `{key}`: `{value if value is not None else 'unknown'}`")
    elif observed["diagnostic_counter_epoch_tracking"] == "incomplete":
        lines += ["", "## Diagnostic counter epoch segments", "- Counter epoch metadata is incomplete; cross-sample totals are withheld."]
    segments = observed.get("diagnostic_generation_segments", [])
    if segments:
        lines += ["", "## Diagnostic generation segments"]
        for segment in segments:
            lines.append(
                f"- Generation `{segment['generation']}`: samples "
                f"`{segment['first_sample']}`–`{segment['last_sample']}`; "
                f"{segment['samples']} sample(s)."
            )
            for key, value in segment["counter_delta_totals"].items():
                lines.append(f"  - `{key}`: `{value if value is not None else 'unknown'}`")
    elif observed["diagnostic_generation_tracking"] == "incomplete":
        lines += ["", "## Diagnostic generation segments", "- Generation metadata is incomplete; cross-sample totals are withheld."]
    lines += ["", "## Findings"]
    if report["findings"]:
        lines.extend(f"- {item}" for item in report["findings"])
    else:
        lines.append("- No configured warning condition was observed in the sampled properties.")
    lines += ["", "## Status transitions"]
    if observed["status_transitions"]:
        for item in observed["status_transitions"]:
            lines.append(f"- Sample {item['sample']}: `{item['property']}` `{item['from']}` → `{item['to']}`")
    else:
        lines.append("- None observed (or status properties were unavailable).")
    lines += ["", "## Interpretation limits"]
    lines.extend(f"- {item}" for item in report["interpretation_cautions"])
    lines.append("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="JSONL produced by capture-intx.py")
    parser.add_argument("--format", choices=("markdown", "json"), default="markdown")
    parser.add_argument("--output", type=Path, help="write report to this path instead of stdout")
    args = parser.parse_args()
    try:
        report = analyze(load_records(args.input))
    except (OSError, ValueError) as exc:
        print(f"analyze-intx: {exc}", file=sys.stderr)
        return 1
    output = json.dumps(report, indent=2, ensure_ascii=False, sort_keys=True) + "\n" if args.format == "json" else render_markdown(report)
    if args.output:
        args.output.write_text(output, encoding="utf-8")
    else:
        sys.stdout.write(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
