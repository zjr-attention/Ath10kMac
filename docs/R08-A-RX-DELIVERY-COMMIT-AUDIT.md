# R08-A — HTT RX delivery commit ordering audit

Date: 2026-12-22
Baseline: recovered R07-Z source line, reconstructed from `Ath10kMac-restructured-20261221.zip` plus cumulative R07-U and R07-V through R07-Z patches.
Scope: `serviceHTTRxOne()` delivery/refill transaction ordering and host regression coverage.

## Finding

`serviceHTTRxOne()` previously called `finishNetworkRX()` immediately after decoding and staging the MPDU, before it:

- allocated or validated replacement DMA buffers;
- synchronized replacement buffers for device access;
- wrote and synchronized the RX ring;
- published and synchronized the new RX index;
- advanced software ring/status indices and pending-MPDU ownership.

Any later failure (for example `htt-refill-allocation`, `htt-refill-buffer-sync`, `htt-refill-ring-sync`, or `htt-refill-index-sync`) returned an error while the completion remained uncommitted. The runtime worker could retry the same completion, causing the staged frame to be submitted to reorder/network delivery a second time. The pre-commit telemetry (`recordRxBlockAck`, `recordRXRate`) and chained-buffer counter could also be updated again.

## Changes

1. Move pending-MPDU underflow validation before refill side effects.
2. Keep `finishNetworkRX()` after all refill DMA operations, ring/index publication, and software ownership advancement.
3. Copy the first completed MPDU descriptor into persistent per-device RX service scratch before recycling/zeroing the DMA buffer; commit BA/rate telemetry only after the completion transaction succeeds.
4. Commit chained-buffer accounting only after ownership advances.
5. Update the extracted host-method fixture and add `finishNetworkRXCalls` assertions for partial-DONE retry and injected RX-index sync failure.
6. Add `tests/test_rx_delivery_commit.py` source-order contracts.

## Residual boundary

`deliverNetworkRX()` still performs decode/defragmentation staging before refill completion. Network/reorder delivery and BA/rate/chained-buffer accounting are deferred until commit, but RX defragmentation state and some decode/drop diagnostics may still be touched before a later refill failure. This increment does not claim full transactional rollback of every decoder-side statistic/state. R08-B should inspect and isolate those remaining pre-commit side effects without moving DMA ownership or weakening fail-closed behavior.

## Validation

- `python3 -m pytest -q`: **243 passed, 26 subtests passed**.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: **243 tests passed**.
- `tests/test_rx_refill.cpp`: compiled with C++17, `-O2 -Wall -Wextra -Werror`, ASan/UBSan; passed, including the new injected RX-index-sync failure assertion and partial completion retry assertions.
- Host stack checks: passed at 16 KB; O0 max frame 1280 bytes, O2 max frame 1024 bytes.
- `sh -n scripts/run-tests.sh`: passed.
- R08-A patch applies cleanly to reconstructed R07-Z baseline.
- ZIP integrity check passed.

## Explicit non-claims

- No macOS Kext build or symbol check was run.
- No Kext load, IOKit runtime, real PCIe/DMA, or physical QCA hardware test was run.
- The recovered source line is not byte-identical to the earlier missing original R07-A build-validated archive. Rebuild this exact package on the target Mac before loading.
