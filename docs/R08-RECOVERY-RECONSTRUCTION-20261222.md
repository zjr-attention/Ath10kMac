# Ath10kMac source recovery and reconstruction record

Date: 2026-12-22
Reconstructed milestone: R08-M (R08-L source line plus integrated offline analyzer)

## Provenance

The recovered full project tree came from `Ath10kMac-restructured-20261221.zip`.
That file is an archive wrapper; its `Ath10kMac/Ath10kMac/` directory is the
project tree. The nested `Ath10kMac-restructured.zip` inside the wrapper is an
older source snapshot and was not used as the project root.

The recovered source is a separate line from the earlier original R07 package
that passed the user's macOS build and symbol check. No build validation is
inherited from that earlier package.

## Reconstructed chain

1. Applied R07-U, R07-V, R07-W, R07-X, R07-Y and R07-Z in order to the recovered
   project tree. Each patch passed an applicability check before application.
2. Applied R08-A and R08-B.
3. R08-C's patch and full-source ZIP were not present in the accessible file
   history. Reconstructed the documented changes from the R08-C report and the
   adjacent source revisions: transactional RXBatch drop diagnostics,
   commit-delayed decode-failure IORegistry samples, and commit-delayed RX
   direct/assembly/chained-buffer counters. Added three source-contract tests.
   This is an explicit reconstruction, not byte-identical restoration of the
   missing R08-C patch.
4. Applied R08-D and R08-E, then restored R08-F through R08-H peer lifecycle
   invalidation/queued peer epoch work.
5. Restored R08-I and R08-J audit/tests, R08-K host INSTALL_KEY command tracking,
   and R08-L security event diagnostics/capture. Some patch hunks required
   context fuzz because the recovered branch had line drift. The resulting
   production methods and extracted host fixtures were reconciled and tested.
6. Integrated the R08-M offline security trace analyzer under `scripts/`,
   `tests/` and `docs/`. This tool is diagnostic-only and does not change the
   firmware protocol or production key authorization policy.

## Validation performed

- `python3 -m py_compile scripts/*.py tests/*.py tests/generators/*.py`: PASS.
- `python3 -m pytest -q`: 306 passed, 26 subtests passed.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: 278 passed.
- `sh -n scripts/run-tests.sh`: PASS.
- Host stack checks: 16 KiB passed; maximum frame 1280 bytes at O0 and 1024
  bytes at O2.
- Focused C++17 O2 `-Wall -Wextra -Werror` ASan/UBSan tests passed:
  `test_rx_pipeline`, `test_network_rx`, `test_security_disconnect`, and
  `test_security`.
- `test_rx_refill` passed without sanitizers. Its ASan/UBSan run did not finish
  within the 300-second execution limit.
- `PERFORMANCE_ONLY=1 sh scripts/run-tests.sh` did not finish within the
  300-second execution limit; the complete runner is not certified passed.

## Not performed / not claimed

This environment does not provide `xcrun` or the macOS SDK. No macOS Kext
compile, link, symbol check, Kext load, IOKit runtime, PCIe/DMA timing, or
physical QCA hardware validation is claimed. The exact reconstructed source must
be rebuilt and symbol-checked on the target Mac before loading.

## Outstanding protocol evidence

- Confirm the one-TID-per-HTT-completion assumption against supported firmware
  descriptors or captures.
- Host peer epochs cannot identify a stale completion first delivered only after
  numeric peer-ID reuse; firmware ordering/flush evidence or hardware captures
  remain necessary.
- `securityCommandSerial` is host-local only. SEC_IND carries no firmware
  command token; a delayed same-peer/same-phase indication remains ambiguous.
- Phase-4 Echo is not a proven CE1 flush barrier, and periodic IORegistry
  snapshots are not a lossless event stream.
