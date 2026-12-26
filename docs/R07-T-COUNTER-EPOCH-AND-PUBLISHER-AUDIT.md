# R07-T — Counter epoch and diagnostic publisher audit

## Scope and provenance

This recovered line is based on `Ath10kMac-restructured-20261221.zip` plus the cumulative R07-F patch and compatible R07-G through R07-S changes. It is not the missing original R07-A build-validated source archive. No production `Ath10kDiagnosticCounterEpoch` or snapshot-sequence property is introduced.

## Counter identity domains

- `Ath10kDiagnosticGeneration` is a proposed per-driver-object generation. It must not be conflated with `getRegistryEntryID()` or a runtime WMI session.
- `Ath10kDiagnosticCounterEpoch` is a proposed counter-reset domain. It must change before or atomically with every reset of all counters whose totals it qualifies.
- `Ath10kDiagnosticSnapshotSequenceBefore/After` is a proposed odd/even publication bracket. It detects a torn publication window only if all writers participate in one serialized protocol; it does not make independently updated atomics a single-instant sample.

## Existing reset and publication facts

- `prepareIRQParity()` resets `_irqObservedCount` to zero.
- `Ath10kIRQObservedCount` is published from the diagnostic publisher.
- The production source does not publish `Ath10kDiagnosticCounterEpoch`, `Ath10kDiagnosticSnapshotSequenceBefore`, or `Ath10kDiagnosticSnapshotSequenceAfter`.
- Eight INTx counters (five base counters plus three typed cause-read outcomes) have separate fields. Their reset sites must be audited before defining an epoch that qualifies all of them.
- `publishDiagnosticProperties()` publishes multiple independent IORegistry properties; it is not an atomic multi-property transaction.
- Startup deferred publication and runtime/WorkLoop maintenance publication must be proven serialized before adding a sequence bracket. The present audit does not establish one common publisher lock across all paths.

## Required next audit before production telemetry

1. Enumerate every writer and reset site for all eight INTx counters and `_irqObservedCount`.
2. Determine which counters reset together and whether any reset independently.
3. Establish serialization of `publishDiagnosticProperties()` and `publishWMIRuntimeProperties()` across startup, WorkLoop, timer, stop, and free paths.
4. Verify IOKit property visibility/order on the target macOS version.
5. Only then define epoch ownership and sequence publication; do not add an epoch merely to make the offline analyzer appear complete.

## Validation boundary

Host tests validate offline segmentation and ambiguity rules only. They do not prove production properties exist, publisher serialization, IORegistry atomicity, Kext build/load, or physical interrupt behavior.
