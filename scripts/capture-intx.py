#!/usr/bin/env python3
"""Capture only Ath10kMac IRQ/INTx diagnostic properties from IORegistry as JSONL."""
from __future__ import annotations

import argparse
import datetime as dt
import json
import re
import subprocess
import sys
import time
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
CONTEXT = (
    "Ath10kDriverVersion",
    "Ath10kIRQMode",
    "Ath10kIRQType",
    "Ath10kIRQIndex",
    "Ath10kIRQObservedCount",
    "Ath10kRuntimeIRQMetadataValid",
    "Ath10kRuntimeIRQAutoDisable",
    "Ath10kRuntimeIRQProviderType",
    "Ath10kRuntimeIRQProviderTypeName",
    "Ath10kRuntimeIRQEventSourcePresent",
    "Ath10kRuntimeIRQArmed",
    "Ath10kRuntimeIRQMaskFailed",
    "Ath10kRuntimeInterruptsEnabled",
    "Ath10kRuntimeIRQWorkers",
    "Ath10kWMIRuntimeActive",
    "Ath10kWMIRuntimePrepared",
    "Ath10kRebootRequired",
    # Optional producer-side continuity/publication metadata. These are
    # intentionally allowlisted even while the current Kext does not publish
    # them, so a future producer implementation is not silently stripped.
    "Ath10kDiagnosticGeneration",
    "Ath10kDiagnosticSnapshotSequenceBefore",
    "Ath10kDiagnosticSnapshotSequenceAfter",
    "Ath10kDiagnosticCounterEpoch",
)
PROPERTY_RE = re.compile(r'^\s*(?:\|\s*)*"(Ath10k[^"]+)"\s*=\s*(.*?)\s*$')
DEVICE_CLASS_RE = re.compile(r"<class\s+Ath10kPCIDevice\b")


def parse_ioreg(text: str) -> dict[str, Any]:
    """Extract a deliberately small allowlist; ignore all unrelated registry data."""
    allowed = set(COUNTERS + CONTEXT)
    values: dict[str, Any] = {}
    for line in text.splitlines():
        match = PROPERTY_RE.match(line)
        if not match or match.group(1) not in allowed:
            continue
        key, raw = match.groups()
        if key in values:
            raise ValueError(f"duplicate allowlisted IORegistry property: {key}")
        raw = raw.strip()
        if raw.startswith('"') and raw.endswith('"'):
            value: Any = raw[1:-1]
        elif raw in ("Yes", "No"):
            value = raw == "Yes"
        else:
            try:
                value = int(raw, 0)
            except ValueError:
                value = raw
        values[key] = value
    return values


def snapshot() -> dict[str, Any]:
    output = subprocess.check_output(
        ["ioreg", "-r", "-c", "Ath10kPCIDevice", "-l", "-w", "0"],
        text=True,
        stderr=subprocess.STDOUT,
    )
    device_count = len(DEVICE_CLASS_RE.findall(output))
    if device_count != 1:
        raise RuntimeError(
            "expected exactly one Ath10kPCIDevice IORegistry snapshot; "
            f"found {device_count}"
        )
    try:
        values = parse_ioreg(output)
    except ValueError as exc:
        raise RuntimeError(str(exc)) from exc
    missing = [key for key in COUNTERS if key not in values]
    if missing:
        raise RuntimeError("missing INTx diagnostic properties: " + ", ".join(missing))
    return values


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=6, help="number of snapshots (default: 6)")
    parser.add_argument("--interval", type=float, default=10.0, help="seconds between snapshots (default: 10)")
    parser.add_argument("--output", type=Path, help="JSONL output file; stdout when omitted")
    args = parser.parse_args()
    if args.count < 2 or args.count > 10000:
        parser.error("--count must be between 2 and 10000")
    if args.interval < 0.1 or args.interval > 86400:
        parser.error("--interval must be between 0.1 and 86400 seconds")

    stream = args.output.open("w", encoding="utf-8") if args.output else sys.stdout
    previous: dict[str, Any] | None = None
    try:
        for index in range(args.count):
            values = snapshot()
            record = {
                "sample": index + 1,
                "wall_time": dt.datetime.now(dt.timezone.utc).isoformat(),
                "monotonic_ns": time.monotonic_ns(),
                "values": values,
            }
            if previous is not None:
                deltas: dict[str, int | None] = {}
                for key in COUNTERS:
                    old, new = previous.get(key), values.get(key)
                    if isinstance(old, int) and isinstance(new, int):
                        # The driver stores these as 32-bit atomic counters.
                        # Modular delta remains valid across one wrap if fewer
                        # than 2^32 events occur between adjacent samples.
                        deltas[key] = (new - old) & 0xFFFFFFFF
                    else:
                        deltas[key] = None
                record["delta_since_previous"] = deltas
            stream.write(json.dumps(record, ensure_ascii=False, sort_keys=True) + "\n")
            stream.flush()
            previous = values
            if index + 1 < args.count:
                time.sleep(args.interval)
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"capture-intx: {exc}", file=sys.stderr)
        return 1
    finally:
        if args.output:
            stream.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
