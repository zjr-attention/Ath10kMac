#!/usr/bin/env python3
"""Capture Ath10kMac WPA2 command/CE3/SEC_IND/Phase-4-Echo metadata as JSONL.

The allowlist deliberately excludes key material, EAPOL frames, MICs, PN and
replay counters. Samples are snapshots, not a lossless event stream. Host
monotonic timestamps and driver uptimeNS values are separate clock domains.
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import re
import subprocess
import sys
import time
import uuid
from pathlib import Path
from typing import Any

COUNTERS = (
    "Ath10kSecurityCommandAttempts",
    "Ath10kSecurityCommandSubmitted",
    "Ath10kSecurityCommandCE3Completions",
    "Ath10kSecurityCommandSECIndications",
    "Ath10kSecurityCommandAcceptedSECIndications",
    "Ath10kSecurityCommandIgnoredSECIndications",
    "Ath10kSecurityCommandDuplicateSECIndications",
)
FIELDS = COUNTERS + (
    "Ath10kSecurityCommandSerial",
    "Ath10kSecurityCommandPhase",
    "Ath10kSecurityCommandPeer",
    "Ath10kSecurityCommandCipher",
    "Ath10kSecurityCommandSecurityGeneration",
    "Ath10kSecurityCommandRXKeyEpoch",
    "Ath10kSecurityCommandPeerIdentityGeneration",
    "Ath10kSecurityCommandLastAttemptNS",
    "Ath10kSecurityCommandLastSubmitNS",
    "Ath10kSecurityCommandLastCE3CompleteNS",
    "Ath10kSecurityCommandLastSECIndicationNS",
    "Ath10kSecurityCommandLastAcceptedSECIndicationNS",
    "Ath10kSecurityCommandLastPhase4EchoNS",
    "Ath10kSecurityCommandPhase4EchoLatencyNS",
    "Ath10kSecurityCommandInFlight",
    "Ath10kSecurityCommandActivePhase",
    "Ath10kSecurityCommandSubmitToCE3NS",
    "Ath10kSecurityCommandSubmitToSECIndNS",
    "Ath10kSecurityCommandCE3ToSECIndNS",
    "Ath10kSecurityCommandCE3BeforeSECIndication",
    "Ath10kSecurityCommandLastResult",
)
PROPERTY_RE = re.compile(r'^\s*(?:\|\s*)*"(Ath10k[^\"]+)"\s*=\s*(.*?)\s*$')


def parse_ioreg(output: str) -> dict[str, Any]:
    allowed = set(FIELDS)
    values: dict[str, Any] = {}
    for line in output.splitlines():
        match = PROPERTY_RE.match(line)
        if not match or match.group(1) not in allowed:
            continue
        key, raw = match.groups()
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


def counter_delta(old: Any, new: Any) -> tuple[int | None, str]:
    if not isinstance(old, int) or isinstance(old, bool) or not isinstance(new, int) or isinstance(new, bool):
        return None, "missing-or-invalid"
    if new < old:
        # A snapshot pair cannot distinguish uint32 wrap from reset.
        return None, "decrease-wrap-or-reset-ambiguous"
    return new - old, "nondecreasing-candidate" if new > old else "unchanged-snapshot"


def snapshot() -> dict[str, Any]:
    output = subprocess.check_output(
        ["ioreg", "-r", "-c", "Ath10kPCIDevice", "-l", "-w", "0"],
        text=True,
        stderr=subprocess.STDOUT,
    )
    values = parse_ioreg(output)
    missing = [key for key in COUNTERS if key not in values]
    if missing:
        raise RuntimeError("missing security diagnostic properties: " + ", ".join(missing))
    return values


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=120, help="number of snapshots (default: 120)")
    parser.add_argument("--interval", type=float, default=0.25, help="seconds between snapshots (default: 0.25)")
    parser.add_argument("--output", type=Path, help="JSONL output file; stdout when omitted")
    args = parser.parse_args()
    if args.count < 2 or args.count > 100000:
        parser.error("--count must be between 2 and 100000")
    if args.interval < 0.05 or args.interval > 3600:
        parser.error("--interval must be between 0.05 and 3600 seconds")

    stream = args.output.open("w", encoding="utf-8") if args.output else sys.stdout
    previous: dict[str, Any] | None = None
    capture_id = uuid.uuid4().hex
    try:
        for index in range(args.count):
            values = snapshot()
            record: dict[str, Any] = {
                "capture_id": capture_id,
                "sample": index + 1,
                "wall_time": dt.datetime.now(dt.timezone.utc).isoformat(),
                "host_monotonic_ns": time.monotonic_ns(),
                "driver_clock": "uptimeNS",
                "values": values,
            }
            if previous is not None:
                deltas: dict[str, int | None] = {}
                statuses: dict[str, str] = {}
                for key in COUNTERS:
                    deltas[key], statuses[key] = counter_delta(previous.get(key), values.get(key))
                record["delta_since_previous"] = deltas
                record["counter_delta_status"] = statuses
                old_serial = previous.get("Ath10kSecurityCommandSerial")
                new_serial = values.get("Ath10kSecurityCommandSerial")
                if isinstance(old_serial, int) and isinstance(new_serial, int):
                    record["command_serial_changed_since_previous"] = new_serial != old_serial
            stream.write(json.dumps(record, ensure_ascii=False, sort_keys=True) + "\n")
            stream.flush()
            previous = values
            if index + 1 < args.count:
                time.sleep(args.interval)
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"capture-security: {exc}", file=sys.stderr)
        return 1
    finally:
        if args.output:
            stream.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
