# R07-S — Diagnostic snapshot consistency contract

## Scope

R07-S adds offline validation for a proposed snapshot-sequence protocol. It does **not** add the sequence property to the production Kext, alter interrupt-path atomics, or claim that IORegistry provides an atomic multi-property transaction.

## Proposed producer contract

A single WorkLoop-owned publisher is the only writer of the diagnostic property batch. Interrupt Filter code continues to update only the existing bounded atomic counters; it must not publish IORegistry properties or acquire a new blocking lock.

For each publication:

1. Read the current 64-bit sequence. It must be even.
2. Publish the next odd value (`sequence + 1`) to `Ath10kDiagnosticSnapshotSequence`.
3. Publish the diagnostic property batch.
4. Publish the next even value (`sequence + 2`) only after all property writes have completed.

The producer must serialize publishers. It must not wrap the 64-bit sequence: if it cannot advance without overflow, it must stop claiming stable snapshots and expose an explicit diagnostic failure rather than reuse an old sequence.

This is a proposed contract, not a statement that current `publishDiagnosticProperties()` implements it. Before production adoption, verify the ordering and visibility guarantees of the exact IOKit `setProperty()` path and all publisher call sites. If those guarantees cannot be established, use an explicit locked snapshot object or report the snapshot as unavailable; do not assume a compiler barrier alone orders IORegistry publication.

## Proposed reader contract

The collector reads the sequence property before reading the diagnostic fields, reads the fields, and reads the sequence again. It stores both values in the JSONL sample as:

- `Ath10kDiagnosticSnapshotSequenceBefore`
- `Ath10kDiagnosticSnapshotSequenceAfter`

A sample is considered publication-stable only if both values are valid unsigned 64-bit integers, equal, and even. The analyzer applies these rules:

- equal and even: stable;
- odd: writer was in a publication window;
- unequal: publication overlapped the read;
- missing or malformed endpoint: incomplete;
- sequence lower than the preceding sample's stable sequence: regression/reset ambiguity.

Intervals touching unstable/incomplete samples, or with a regressed sequence, do not contribute counter deltas. A partial sum is never presented as a complete total. Legacy captures without either sequence endpoint remain analyzable in legacy-unverified mode; this compatibility mode is not evidence of snapshot consistency.

## Critical limitation: atomic counters are independently updated

The sequence brackets the WorkLoop's IORegistry property-publication batch. It does **not** freeze counters while the publisher reads them. A Filter may increment one counter while the publisher is copying another. Therefore a stable sequence proves only that the reader did not overlap a *publisher batch* according to the proposed protocol; it does not prove that all independently updated atomics represent one exact instant.

If exact cross-counter coherence is required, a separate design is needed. Candidate approaches include a bounded double-buffered snapshot with a safe ownership protocol, or per-counter event epochs/watermarks. Do not add a spin lock or blocking lock to the interrupt Filter merely to make a diagnostic display coherent. For the current diagnostic purpose, describe values as individually sampled atomic counters within a stable publication batch.

## Generation and reset boundaries

`Ath10kDiagnosticGeneration` identifies a driver-object instance only if the producer guarantees uniqueness and non-reuse. It is distinct from the snapshot sequence. A counter reset inside one object lifetime needs its own counter epoch or an explicit reset event; object generation alone is insufficient. This patch does not introduce either production property.

## Validation coverage

`tests/test_intx_analysis.py` covers stable even sequences, odd sequences, before/after mismatch, incomplete metadata, sequence regression, and legacy captures. The tests validate offline interpretation only; they do not validate IOKit ordering, concurrency, or hardware interrupt behavior.
