#!/usr/bin/env python3
"""Conservative offline analyzer for Ath10kMac R08-L security JSONL snapshots.

Accepts both flat property dictionaries and the capture-security.py envelope.
Capture sessions and host monotonic resets are kept separate; no firmware
transaction identity or cross-clock ordering is inferred.
"""
from __future__ import annotations
import argparse, json, sys
from pathlib import Path
from typing import Any

COUNTERS = (
    "Ath10kSecurityCommandAttempts", "Ath10kSecurityCommandSubmitted",
    "Ath10kSecurityCommandCE3Completions", "Ath10kSecurityCommandSECIndications",
    "Ath10kSecurityCommandAcceptedSECIndications", "Ath10kSecurityCommandIgnoredSECIndications",
    "Ath10kSecurityCommandDuplicateSECIndications",
)
FIELDS = {
    "serial": "Ath10kSecurityCommandSerial", "phase": "Ath10kSecurityCommandPhase",
    "peer": "Ath10kSecurityCommandPeer", "cipher": "Ath10kSecurityCommandCipher",
    "securityGeneration": "Ath10kSecurityCommandSecurityGeneration",
    "rxKeyEpoch": "Ath10kSecurityCommandRXKeyEpoch",
    "peerIdentityGeneration": "Ath10kSecurityCommandPeerIdentityGeneration",
    "inFlight": "Ath10kSecurityCommandInFlight", "activePhase": "Ath10kSecurityCommandActivePhase",
    "lastAttemptNS": "Ath10kSecurityCommandLastAttemptNS",
    "lastSubmitNS": "Ath10kSecurityCommandLastSubmitNS",
    "lastCE3CompleteNS": "Ath10kSecurityCommandLastCE3CompleteNS",
    "lastSECIndicationNS": "Ath10kSecurityCommandLastSECIndicationNS",
    "lastAcceptedSECIndicationNS": "Ath10kSecurityCommandLastAcceptedSECIndicationNS",
    "lastPhase4EchoNS": "Ath10kSecurityCommandLastPhase4EchoNS",
    "phase4EchoLatencyNS": "Ath10kSecurityCommandPhase4EchoLatencyNS",
    "submitToCE3NS": "Ath10kSecurityCommandSubmitToCE3NS",
    "ce3ToSECIndNS": "Ath10kSecurityCommandCE3ToSECIndNS",
    "ce3BeforeSECIndication": "Ath10kSecurityCommandCE3BeforeSECIndication",
}
COUNTER_NAMES = {
    "Ath10kSecurityCommandAttempts": "attempts", "Ath10kSecurityCommandSubmitted": "submitted",
    "Ath10kSecurityCommandCE3Completions": "ce3Completions",
    "Ath10kSecurityCommandSECIndications": "secIndications",
    "Ath10kSecurityCommandAcceptedSECIndications": "acceptedSECIndications",
    "Ath10kSecurityCommandIgnoredSECIndications": "ignoredSECIndications",
    "Ath10kSecurityCommandDuplicateSECIndications": "duplicateSECIndications",
}


def parse_value(v: Any) -> Any:
    if isinstance(v, str):
        s = v.strip()
        if s.lower() in ("true", "yes"): return True
        if s.lower() in ("false", "no"): return False
        try:
            if s and (s.isdigit() or (s[0] == "-" and s[1:].isdigit())): return int(s)
        except (ValueError, IndexError): pass
    return v


def normalize(record: dict) -> dict:
    # capture-security.py wraps I/O Registry values in `values`; preserve the
    # envelope metadata and let explicit top-level values win on collisions.
    nested = record.get("values")
    out = {k: parse_value(v) for k, v in nested.items()} if isinstance(nested, dict) else {}
    out.update({k: parse_value(v) for k, v in record.items() if k != "values"})
    for short, long_name in FIELDS.items():
        if long_name in out: out[short] = out[long_name]
    return out


def valid_uint(v):
    return isinstance(v, int) and not isinstance(v, bool) and v >= 0


def _capture_segments(samples: list[dict]) -> list[int]:
    """Assign conservative stream epochs at explicit capture/reboot boundaries."""
    epochs, epoch = [], 0
    previous_capture = None
    previous_mono = None
    previous_sample = None
    for s in samples:
        capture = s.get("capture_id")
        mono = s.get("host_monotonic_ns")
        sample_no = s.get("sample")
        boundary = False
        if capture is not None and previous_capture is not None and capture != previous_capture:
            boundary = True
        if valid_uint(mono) and valid_uint(previous_mono) and mono < previous_mono:
            boundary = True  # host monotonic clock reset (typically reboot or stream splice)
        if valid_uint(sample_no) and valid_uint(previous_sample) and sample_no < previous_sample:
            boundary = True  # concatenated/restarted capture without a capture_id
        if boundary: epoch += 1
        epochs.append(epoch)
        if capture is not None: previous_capture = capture
        if valid_uint(mono): previous_mono = mono
        if valid_uint(sample_no): previous_sample = sample_no
    return epochs


def analyze(records: list[dict]) -> dict:
    samples = [normalize(x) for x in records]
    epochs = _capture_segments(samples)
    tx = {}
    for i, s in enumerate(samples):
        serial = s.get("serial")
        if not valid_uint(serial) or serial == 0:
            continue
        capture = s.get("capture_id")
        # The stream epoch protects legacy captures with no explicit capture_id.
        key = (str(capture) if capture is not None else "legacy", str(epochs[i]), str(serial))
        item = tx.setdefault(key, {"serial": serial, "captureId": capture,
                                   "captureEpoch": epochs[i], "sampleIndexes": [], "contexts": {},
                                   "counters": {}, "timestamps": {}, "findings": []})
        item["sampleIndexes"].append(i)
        if valid_uint(s.get("host_monotonic_ns")):
            item.setdefault("hostMonotonicNS", []).append({"sample": i, "value": s["host_monotonic_ns"]})
        for name in ("phase", "peer", "cipher", "securityGeneration", "rxKeyEpoch",
                     "peerIdentityGeneration", "inFlight", "activePhase"):
            value = s.get(name)
            if value is not None:
                item["contexts"].setdefault(name, [])
                if not item["contexts"][name] or item["contexts"][name][-1] != value:
                    item["contexts"][name].append(value)
        for counter, short in COUNTER_NAMES.items():
            value = s.get(counter)
            if valid_uint(value):
                item["counters"].setdefault(short, []).append({"sample": i, "value": value})
        for name in ("lastAttemptNS", "lastSubmitNS", "lastCE3CompleteNS",
                     "lastSECIndicationNS", "lastAcceptedSECIndicationNS",
                     "lastPhase4EchoNS", "phase4EchoLatencyNS", "submitToCE3NS",
                     "ce3ToSECIndNS", "ce3BeforeSECIndication"):
            value = s.get(name)
            if value is not None:
                item["timestamps"].setdefault(name, []).append({"sample": i, "value": value})

    for item in tx.values():
        counters = item["counters"]
        for name, points in counters.items():
            deltas = []
            for a, b in zip(points, points[1:]):
                if b["value"] < a["value"]:
                    deltas.append({"fromSample": a["sample"], "toSample": b["sample"],
                                   "status": "decrease-wrap-or-reset-ambiguous", "delta": None})
                else:
                    deltas.append({"fromSample": a["sample"], "toSample": b["sample"],
                                   "status": "candidate-nondecreasing-delta", "delta": b["value"] - a["value"]})
            item.setdefault("counterDeltas", {})[name] = deltas
            if any(d["delta"] is None for d in deltas):
                item["findings"].append({"level":"unknown", "code":"counter-discontinuity",
                                         "counter":name, "message":"Counter decreased; wrap vs reset cannot be distinguished."})
        ctx = item["contexts"]
        for name, values in ctx.items():
            if len(values) > 1 and name in ("peer", "cipher", "securityGeneration", "rxKeyEpoch", "peerIdentityGeneration"):
                item["findings"].append({"level":"review", "code":"context-changed-within-serial",
                                         "field":name, "values":values})
        ts = item["timestamps"]
        def last(name):
            vals = ts.get(name, [])
            return vals[-1]["value"] if vals else None
        submit, ce3 = last("lastSubmitNS"), last("lastCE3CompleteNS")
        accepted, echo = last("lastAcceptedSECIndicationNS"), last("lastPhase4EchoNS")
        # Timestamp arithmetic is enabled only for the real capture envelope,
        # where capture identity + host monotonic ordering are available.
        trusted_capture_clock = item["captureId"] is not None and len(item.get("hostMonotonicNS", [])) > 0
        if submit is not None and ce3 is not None:
            if trusted_capture_clock and valid_uint(submit) and valid_uint(ce3) and ce3 >= submit:
                item.setdefault("derived", {})["hostSubmitToCE3NS"] = ce3 - submit
            elif not trusted_capture_clock:
                item["findings"].append({"level":"unknown","code":"timestamp-epoch-unverified",
                                         "message":"Legacy flat records lack capture identity/host monotonic metadata; timestamp subtraction suppressed."})
            else:
                item["findings"].append({"level":"unknown","code":"submit-ce3-clock-or-order-invalid",
                                         "message":"Submit/CE3 timestamps are missing, regressed, or in an unexpected order."})
        if ce3 is not None and accepted is not None:
            if trusted_capture_clock and valid_uint(ce3) and valid_uint(accepted):
                item.setdefault("derived", {})["hostCE3ToAcceptedSECIndNS"] = accepted - ce3 if accepted >= ce3 else None
                if accepted < ce3:
                    item["findings"].append({"level":"info","code":"secind-observed-before-ce3",
                                             "message":"Host observed accepted SEC_IND before CE3 completion; this is not firmware production order."})
            elif not trusted_capture_clock:
                item["findings"].append({"level":"unknown","code":"timestamp-epoch-unverified",
                                         "message":"Legacy flat records lack capture identity/host monotonic metadata; timestamp subtraction suppressed."})
        if echo is not None:
            item.setdefault("derived", {})["phase4EchoObserved"] = True
            item["findings"].append({"level":"info","code":"echo-not-a-ce1-barrier",
                                     "message":"Phase-4 Echo is a CE2 observation only; it does not prove CE1 SEC_IND flush."})
        item["findings"].append({"level":"unknown","code":"snapshot-not-event-stream",
                                 "message":"IORegistry snapshots may miss events and do not provide lossless transaction history."})
    return {"schema":"ath10kmac-r08n-security-analysis-v2", "sampleCount":len(samples),
            "captureEpochCount":(max(epochs)+1 if epochs else 0), "transactionCount":len(tx),
            "transactions":list(tx.values()), "globalFindings":[
                {"level":"unknown","code":"host-serial-not-wire-token","message":"securityCommandSerial is host-local and cannot correlate a delayed SEC_IND on the wire."},
                {"level":"unknown","code":"no-cross-ce-barrier","message":"CE3 completion, CE2 Echo, and host polling order do not establish a firmware CE1 flush barrier."},
                {"level":"unknown","code":"clock-domains","message":"Driver uptimeNS is not interchangeable with host monotonic or UTC; arithmetic requires a single identified capture epoch."},
                {"level":"unknown","code":"snapshot-not-lossless","message":"Periodic IORegistry snapshots can miss transient events and cannot prove absence of an event."}]}


def markdown(report: dict) -> str:
    lines = ["# Ath10kMac R08-N Security Trace Analysis", "", f"- Samples: {report['sampleCount']}",
             f"- Capture epochs: {report['captureEpochCount']}", f"- Host serial groups: {report['transactionCount']}", "",
             "## Global interpretation limits", ""]
    for f in report["globalFindings"]: lines.append(f"- **{f['level'].upper()} — {f['code']}**: {f['message']}")
    for tx in report["transactions"]:
        lines += ["", f"## Host serial {tx['serial']} (capture {tx['captureId'] or tx['captureEpoch']})", "",
                  f"- Samples: {', '.join(map(str, tx['sampleIndexes']))}",
                  f"- Context: `{json.dumps(tx['contexts'], sort_keys=True)}`",
                  f"- Derived: `{json.dumps(tx.get('derived', {}), sort_keys=True)}`", "- Findings:"]
        for f in tx["findings"]: lines.append(f"  - **{f['level'].upper()} — {f['code']}**: {f['message']}")
        if not tx["findings"]: lines.append("  - None.")
    return "\n".join(lines) + "\n"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("input", type=Path); p.add_argument("--format", choices=("json","markdown"), default="markdown")
    p.add_argument("--output", type=Path); args = p.parse_args(); records = []
    with args.input.open(encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if not line.strip(): continue
            try: value = json.loads(line)
            except json.JSONDecodeError as e: p.error(f"line {n}: {e}")
            if not isinstance(value, dict): p.error(f"line {n}: expected JSON object")
            records.append(value)
    report = analyze(records)
    output = json.dumps(report, indent=2, sort_keys=True) + "\n" if args.format == "json" else markdown(report)
    if args.output: args.output.write_text(output, encoding="utf-8")
    else: sys.stdout.write(output)

if __name__ == "__main__": main()
