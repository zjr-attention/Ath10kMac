# R08-N — Offline Security Trace Analyzer Hardening

This offline analyzer consumes JSONL snapshots produced by the R08-L
`scripts/capture-security.py` collector. R08-N adds direct support for the
collector envelope (`capture_id`, host timestamps, and nested `values`) and
separates reused serials across capture sessions and detected host monotonic resets. It groups observations by the
host-local `securityCommandSerial`, reports counter discontinuities and
context changes, and computes only host-observed timestamp differences.

## Usage

```sh
python3 scripts/analyze-security.py security-events.jsonl
python3 scripts/analyze-security.py security-events.jsonl --format json --output security-report.json
```

## Interpretation rules

- Host serial is not a firmware transaction identifier and is not present in
  SEC_IND. Grouping by it is an organizational aid only.
- Counter decreases are wrap/reset ambiguous; no delta is asserted.
- Nondecreasing deltas are candidates, because a reset followed by increments
  may be invisible between snapshots.
- Capture runs receive a unique `capture_id`. A host monotonic regression or
  sample-number regression starts a new capture epoch. Reused host serials are
  not merged across epochs.
- Timestamp subtraction is emitted only for records with capture identity and
  host monotonic metadata. Legacy flat records remain readable, but their clock
  epoch is unverified and arithmetic is suppressed. Driver uptimeNS, host
  monotonic, and UTC capture timestamps are separate clock domains.
- CE3 completion and CE2 Phase-4 Echo are not CE1 flush barriers.
- A snapshot stream can miss events and is not lossless. Findings are labelled
  `info`, `review`, or `unknown`; the analyzer does not claim proof of firmware
  ordering or key-install correctness.
- No key material, EAPOL payload, MIC, PN, replay counter, or packet content is
  read or emitted.

The analyzer accepts both the historical flat-property fixture format and the
actual nested JSONL envelope emitted by `capture-security.py`.

The analyzer is deliberately read-only and does not modify the driver or the
SEC_IND acceptance policy.
