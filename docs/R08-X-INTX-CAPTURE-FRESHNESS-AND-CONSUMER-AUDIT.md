# R08-X — INTx capture freshness and consumer contract audit

Date: 2026-12-24

## Scope

Audit the path from IORegistry publication through `capture-intx.py` into
`analyze-intx.py`. This increment changes the host-side capture allowlist and
its tests only. It does not change production Kext C++.

## Findings

1. `analyze-intx.py` already recognizes four optional continuity/publication
   fields: `Ath10kDiagnosticGeneration`,
   `Ath10kDiagnosticSnapshotSequenceBefore`,
   `Ath10kDiagnosticSnapshotSequenceAfter`, and
   `Ath10kDiagnosticCounterEpoch`. Its interval logic withholds totals when
   driver-object generation is absent/changed, counter epoch is incomplete or
   changed, or the snapshot sequence is unstable/regressed.
2. Before R08-X, `capture-intx.py` allowlisted only counters and runtime IRQ
   context. It therefore discarded all four fields even if a future or test
   producer supplied them. This prevented the real capture path from ever
   exercising the analyzer's already-implemented metadata gates.
3. The current production Kext does not publish these four properties. Adding
   them to the capture allowlist does not create metadata, imply validity, or
   make current captures more trustworthy. Current real captures continue to
   report driver-object continuity, counter epoch, and snapshot bracketing as
   unavailable unless a producer actually supplies them.
4. `capture-intx.py` emits convenience modular deltas without identity gating;
   `analyze-intx.py` recomputes intervals from raw counter values and applies
   generation/epoch/snapshot checks before promoting totals. The capture-side
   delta is therefore not an authoritative aggregate and must not be consumed
   as such. The analyzer remains the authority for trusted totals.
5. Eight independent IORegistry `setProperty()` calls are not an atomic
   transaction. A sequence bracket, if implemented later, can identify a
   publication window but cannot turn independently updated source counters
   into one single-instant atomic sample.

## Change

- Added the four optional metadata property names to the strict capture
  allowlist. Unknown properties remain excluded.
- Added tests proving metadata is preserved when present and remains optional
  for legacy producers.
- No new required properties; existing capture compatibility is retained.
- No production C++ changes.

## Decision and gates

- Keep `analyze-intx.py` as the only authority for cross-sample counter totals.
- Do not infer a driver generation from provider registry identity.
- Do not infer a counter epoch from object generation or snapshot sequence.
- Do not claim a stable sequence protocol until a producer implements a
  serialized publication protocol and target-side tests exercise it.
- A later production implementation must define generation allocation and
  non-reuse, counter reset/epoch coupling, publication serialization, and
  consumer behavior before exposing these properties.

## Validation boundary

This is a host-side capture/analysis contract change. Host tests can verify
allowlisting and analyzer gating but cannot validate IORegistry timing,
producer concurrency, target Kext build/load, interrupt latency, or hardware.
No target `make kext` is required for this increment.
