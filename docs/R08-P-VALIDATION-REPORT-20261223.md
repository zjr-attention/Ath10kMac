# Ath10kMac R08-P validation report — 2026-12-23

## Change summary

R08-P makes INTx cross-sample counter totals fail closed unless adjacent
samples carry the same valid `Ath10kDiagnosticGeneration`. Missing generation
now yields `driver_identity_unknown`; counter epoch and snapshot metadata remain
independent checks and cannot stand in for driver-object identity.

Changed source files:

- `scripts/analyze-intx.py`
- `tests/test_intx_analysis.py`
- `Ath10kMac-REFACTOR-PLAN.md`
- `docs/R08-P-INTX-DRIVER-OBJECT-CONTINUITY.md`
- `docs/R08-P-VALIDATION-REPORT-20261223.md`

Package metadata correction:

- `scripts/run-connectivity.sh` is mode `0755`. The recovered baseline archive
  did not preserve the executable bit, and the full test suite detected it.

## Validation results

| Check | Result |
|---|---:|
| Focused INTx analysis + capture pytest | 39 passed |
| Full pytest | 318 passed, 26 subtests passed |
| Full unittest discovery | 290 tests OK |
| Python bytecode compilation | PASS |
| Shell syntax checks (`scripts/*.sh`) | PASS |
| 16 KiB host stack checks | PASS; O0 max frame 1280 B, O2 max frame 1024 B |
| `scripts/run-connectivity.sh` executable mode | `0755` |

The first full pytest invocation caught the missing execute bit; after fixing it,
the complete pytest suite was rerun and passed. The unittest discovery run also
passed and emitted the stack-check results shown above.

## Validation boundary

This increment changes only host-side analysis, tests, documentation, and a
script permission. No production Kext C++ was changed. No macOS Kext build,
link, symbol check, Kext load, target-Mac IOKit capture, or physical QCA hardware
test was performed or is claimed.
