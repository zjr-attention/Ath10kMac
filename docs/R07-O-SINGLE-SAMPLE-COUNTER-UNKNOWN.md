# R07-O — single-sample counter totals remain unknown

## Finding

R07-N documents that a one-sample capture has no interval and cannot establish
counter increments. However, `scripts/analyze-intx.py` returned a total of `0`
for every counter whose value was an integer in that single sample. That turned
an unavailable delta into an asserted zero-event result.

## Change

The analyzer now computes totals only when at least one interval exists and all
expected intervals contain a valid delta for that counter. Otherwise the total
is `None` (JSON `null`, rendered as `unknown`).

This preserves the distinction between:

- a measured zero delta across one or more valid intervals; and
- no measurable interval, or incomplete interval data.

## Tests

`test_single_sample_counter_totals_are_unknown` supplies non-zero counter
snapshots in a one-record capture and verifies every total is unknown and the
Markdown report renders that state as unknown. Existing tests continue to cover
valid zero/non-zero deltas, 32-bit wrap, and incomplete interval data.

## Scope and safety

This is an offline diagnostic correctness fix only. It does not change the
production Kext, interrupt filter/action behavior, shared-INTx ownership,
masking, CE acknowledgement, power management, or DMA quarantine.

## Validation boundary

The focused Python unit tests and syntax checks validate the analyzer only.
They do not establish macOS Kext build/load or physical interrupt behavior.
