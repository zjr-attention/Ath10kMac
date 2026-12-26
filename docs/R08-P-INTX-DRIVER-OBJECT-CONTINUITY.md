# R08-P — INTx driver-object continuity guard (2026-12-23)

## Finding

The INTx analyzer previously treated an absent `Ath10kDiagnosticGeneration`
property as a legacy-compatible mode and could still mark adjacent counter
deltas as measured. That is not a defensible identity assumption for the
production collector: the current Kext does not publish a verified
driver-object generation. `Ath10kPMDriverGeneration` is populated from
`getRegistryEntryID()` and identifies the provider's IORegistry entry, not the
lifetime of the `Ath10kPCIDevice` C++ object.

A matching `Ath10kDiagnosticCounterEpoch` is not a substitute. An epoch can
identify a counter-reset domain, but does not establish that the two samples
were emitted by the same driver object. Likewise, stable snapshot-sequence
metadata (if a producer implements the protocol) addresses publication
consistency, not object identity.

## Change

- Withhold adjacent counter deltas unless both samples carry valid,
  non-zero `Ath10kDiagnosticGeneration` values and those values match.
- Report `driver_identity_unknown` when generation is not published.
- Keep `generation_unknown` for incomplete generation metadata and
  `generation_boundary` for a changed generation.
- Emit a finding and a Markdown report section explaining why totals are
  withheld when driver-object continuity is unavailable.
- Retain counter-epoch and snapshot-sequence checks as independent additional
guards; neither can override missing driver-object identity.
- Synthetic analyzer fixtures explicitly provide a generation when testing
  trusted same-object deltas. Legacy fixtures remove it and assert fail-closed
  behavior. A dedicated test proves that a matching counter epoch alone is
  insufficient.

## Scope and safety

Only `scripts/analyze-intx.py`, its host-side tests, this audit note, and the
refactor plan are changed. No production Kext C++ or collector protocol is
changed. This deliberately avoids inventing a driver-object generation field
or treating provider identity as one.

## Validation

Focused validation after the analyzer and fixture updates:

- `python -m pytest -q -p no:cacheprovider tests/test_intx_analysis.py tests/test_intx_capture.py`
- Result: **39 passed**.

Full repository validation and package SHA-256 are recorded in the current
rolling source-package report after completion. No macOS Kext build, Kext load,
IOKit runtime test, or physical hardware test is claimed by this host-side
change.
