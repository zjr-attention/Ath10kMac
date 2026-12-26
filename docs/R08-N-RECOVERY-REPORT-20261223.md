# Ath10kMac source recovery report — 2026-12-23

## Recovered baseline

The current reproducible source tree is R08-N. It was rebuilt from the Library's
`Ath10kMac-restructured-20261221.zip` input and the surviving patch chain:

1. R07-U, R07-V, R07-W, R07-X, R07-Y, R07-Z.
2. R08-A and R08-B.
3. R08-B-to-R08-M reconstructed cumulative patch.
4. R08-M-to-R08-N patch.

The base archive SHA-256 is
`d9149779a0f85fd08b4855993da0216aec9fb1ef9eb767f4c885049ad84f5050`.
The R08-B-to-R08-M patch SHA-256 is
`ac49d9fba29430bd9c85cc12763652a1b4c20de0953ac7472c71200c2c8a7a93`.
The R08-M-to-R08-N patch SHA-256 is
`18eacc80885cee23a90c980c552371270c29b6b263e3f34f970133ca4066ce76`.

The original R08-C patch/archive was missing; the R08-M reconstruction report
records that its behavior was reconstructed from the surviving report/source
contracts. Therefore this is a documented reconstruction, not byte-identical
recovery of the missing historical full-source package.

## Validation actually run in this recovery

- `unzip -t` on the base archive: PASS.
- `git apply --check` and application for each patch in the chain: PASS.
- `python3 -m py_compile scripts/*.py tests/*.py tests/generators/*.py`: PASS.
- `sh -n scripts/run-tests.sh`: PASS.
- `python3 -m pytest -q`: 311 passed, 26 subtests passed.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: 283 passed.
- 16 KiB host stack checks: PASS; maximum frame 1280 bytes O0 / 1024 bytes O2.
- Full host C++ runner, macOS Kext build/link/symbol check, Kext load, IOKit
  runtime and physical QCA hardware tests: NOT RUN in this recovery.

## Historical milestones not integrated

Historical messages describe R08-O through R08-W diagnostic tooling changes,
including JSONL capture/session/schema validation. Their exact source patches and
full-source ZIP are not available in the current Library/runtime. The recorded
R08-W ZIP SHA-256 `acf4145445790002759e58c9551aae105b2e2eb72091790bf3647cf6fedee9b7`
was not independently verifiable here and is not attributed to this package.
R08-X history conflicts; it is not treated as an authoritative source revision.

## Single-package policy

The only retained current full-source package is
`/Ath10kMac/Ath10kMac-latest-full-source.zip`. Future source changes overwrite
this same path after validation. No milestone-specific full-source ZIPs are kept.

## Archive permission correction — 2026-12-23

A clean extraction of the current full-source ZIP exposed that
`scripts/run-connectivity.sh` had mode `0644`, despite its direct-launch contract
and the existing `tests/test_app_launcher_permissions.py` check. The source tree
was corrected to mode `0755`. This is a packaging/metadata correction only; no
production C++ or diagnostic behavior changed.

Validation after the correction:

- `scripts/run-connectivity.sh` mode: `0755`.
- Full `python3 -m pytest -q -p no:cacheprovider`: 311 passed, 26 subtests passed.
- Full `python3 -m unittest discover -s tests -p 'test_*.py' -q`: 283 passed.
- Python bytecode compilation and shell syntax checks: PASS.
- `scripts/run-maintenance-tests.sh`: INCOMPLETE; execution reached the station
  maintenance test and was terminated at the 300-second command limit. It is not
  counted as a pass.
- macOS Kext build/link/symbol check and physical hardware validation: NOT RUN.
