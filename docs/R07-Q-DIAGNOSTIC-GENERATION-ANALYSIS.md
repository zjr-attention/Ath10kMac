# R07-Q — diagnostic generation-aware capture analysis

## Scope and implementation status

R07-Q extends only the offline `scripts/analyze-intx.py` analyzer and its host
unit tests. It does not modify the production Kext, IORegistry publication,
interrupt filtering, WorkLoop scheduling, mask/ack ordering, PM, or DMA policy.

The analyzer recognizes the proposed numeric property
`Ath10kDiagnosticGeneration` when it is present in every sample. The recovered
R07 source baseline does not publish this property, and the current capture
script does not collect it. Therefore generation-aware behavior is currently
validated with synthetic JSONL fixtures only; it is not active on hardware.

## Required producer contract before production adoption

A future producer must define and verify all of the following before the
property can be trusted:

1. Nonzero unsigned 64-bit value, represented losslessly in the capture JSON.
2. Unique for each provider/driver instance within the capture session; values
   must not be reused during that session.
3. Changed before any diagnostic counter is reset or reinitialized.
4. Published atomically with the same snapshot as the counters, so a sample
   cannot combine a generation from one lifecycle with counters from another.
5. A separate boot/session identity is required if capture files may be joined
   across reboots; a per-boot generation alone is not globally unique.
6. Missing, malformed, zero, or partially published values remain unknown; the
   analyzer must not synthesize an identity from timestamps or addresses.

The property name is a proposed interface, not a claim that the driver currently
exports it. The production implementation must choose a kernel-safe allocation
and synchronization strategy after reviewing the actual IOKit lifecycle and
SDK contracts.

## Analyzer behavior

- No sample publishes the property: retain legacy analysis, explicitly report
  generation tracking as unavailable.
- Every sample publishes a valid value and adjacent samples match: calculate
  deltas within that contiguous generation segment.
- The value changes: mark the interval as a generation boundary, do not
  calculate a cross-boundary delta, and report totals separately per segment.
  The overall capture total is unknown when it spans multiple generations.
- Only some samples publish a valid value: report generation tracking as
  incomplete and withhold all cross-sample aggregate totals.
- A counter decreases while the generation remains unchanged: retain the
  modular candidate but continue to mark wrap-versus-reset ambiguous. A
  generation property cannot disambiguate a counter reset that failed to
  advance the generation.
- A one-sample segment has no interval and therefore has unknown totals.

Segments are contiguous runs, not a dictionary keyed by generation. This avoids
silently merging non-adjacent segments if a producer violates the no-reuse
contract.

## IRQ event-correlation boundary

Generation identifies a diagnostic lifecycle, not an individual interrupt.
It does not establish a one-to-one relationship between Filter invocations and
WorkLoop Actions. IOKit may coalesce notifications; no pending-depth or
per-event identity is inferred from cumulative counter differences.

## Validation

`python3 -m unittest tests/test_intx_analysis.py -v` exercises legacy captures,
valid same-generation deltas, generation boundaries, incomplete metadata,
within-generation counter decreases, and Markdown rendering. These are host
analyzer tests, not Kext or hardware tests.
