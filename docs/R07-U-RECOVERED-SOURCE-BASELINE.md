# R07-U — Recovered INTx diagnostic source baseline

## Result and provenance

R07-U produces a reproducible recovered source line, not a claim that the missing original `Ath10kMac-R07-full-source-PCH-fix-20261221.zip` has been recovered byte-for-byte.

Base archive:

- `Ath10kMac-restructured-20261221.zip`
- SHA-256: `d9149779a0f85fd08b4855993da0216aec9fb1ef9eb767f4c885049ad84f5050`

The cumulative R07-F patch was applied to this archive with path strip level 3 and passed a clean dry-run. R07-G through R07-L were then applied in sequence and each passed `git apply --check`. R07-N's production/header/runtime/capture changes were applied after L; its pre-M analyzer/test-file addition was intentionally excluded because M supplies the richer offline analyzer. M and O–T analyzer behavior was then merged into the eight-counter N schema, with regression tests adapted to that schema.

The known PCH prerequisite fix was also restored: `Ath10kPCIDevice.cpp` and `Ath10kNetwork.cpp` are the first prerequisites for their respective object rules, because the compiler recipes use `$<`.

## Production changes present

- Typed production MMIO outcomes remain `Granted`, `Deferred`, `Denied`, and `Fault`, with the existing boolean read/write wrappers preserved.
- MSI deferred IRQ handling and lifecycle checks from the cumulative F baseline are present.
- INTx cause-read outcomes remain fail-closed. `Deferred`, `Denied`, and `Fault` are counted separately; no unresolved shared-line cause is treated as positively owned.
- Eight INTx counters are published through the diagnostic publisher:
  - `Ath10kINTxCauseReadFailureCount`
  - `Ath10kINTxCauseDeferredCount`
  - `Ath10kINTxCauseDeniedCount`
  - `Ath10kINTxCauseFaultCount`
  - `Ath10kINTxCauseAllOnesCount`
  - `Ath10kINTxNotOursCount`
  - `Ath10kINTxOwnedCount`
  - `Ath10kINTxMaskFailureCount`
- Runtime IRQ provider metadata is collected and published: Event Source AutoDisable, provider interrupt type, metadata validity, and a provider-type label. Query failure is diagnostic only and does not change IRQ policy.
- `scripts/capture-intx.py` collects only an explicit allowlist; `scripts/analyze-intx.py` consumes the resulting JSONL and reports typed outcomes, missing data, counter reset/wrap ambiguity, generation boundaries, snapshot-sequence consistency, and proposed counter-epoch segmentation.
- The analyzer recognizes proposed `Ath10kDiagnosticGeneration`, `Ath10kDiagnosticSnapshotSequenceBefore/After`, and `Ath10kDiagnosticCounterEpoch` fields. The production Kext does **not** publish these proposed fields in this source line. Their analysis paths are synthetic-fixture-only.
- The PCH `$<` prerequisite ordering is fixed and covered by a regression test.

## Validation performed in this environment

Passed:

- `python3 -m pytest -q`: **219 passed, 26 subtests passed**.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: **219 tests passed**.
- Python syntax checks for `capture-intx.py`, `analyze-intx.py`, and `check-kext-symbols.py`.
- `sh -n scripts/run-tests.sh`.
- Analyzer JSON and Markdown CLI end-to-end fixture; capture/analyzer help output.
- Capture and analyzer counter allowlists match exactly.
- `test_runtime_intx_policy.cpp` compiled with C++17, `-Wall -Wextra -Werror`, ASan/UBSan and passed.
- `make -n` for both `Ath10kPCIDevice.o` and `Ath10kNetwork.o` shows the `.cpp` translation unit as `$<`.
- The cumulative R07-U patch applies cleanly to an independently extracted pristine base archive.

Not performed:

- No macOS Kext build or symbol check in this Linux environment.
- No Kext load, IOKit runtime validation, physical QCA device test, or live IORegistry capture.
- The full C++ host runner was not reported as passed; only the standalone INTx policy model was compiled and run here.

The user's previous macOS build/symbol-check result applies to the earlier PCH-fixed source package, not automatically to this recovered cumulative branch. Rebuild and symbol-check this exact package on the target Mac before loading it.

## Next required hardware-facing checks

1. Rebuild and run `scripts/check-kext-symbols.py` on the target macOS x86_64 machine.
2. Confirm all eight INTx counters and four provider metadata properties appear in IORegistry.
3. Capture a short JSONL sample window with `scripts/capture-intx.py` and analyze it with `scripts/analyze-intx.py`.
4. Verify the counters' reset sites and publisher serialization before adding production snapshot sequence or counter epoch properties.
5. Validate MSI and shared INTx delivery behavior separately on the actual provider and QCA hardware.
