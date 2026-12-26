# R08-B — RX defragmentation commit boundary

Date: 2026-12-22  
Baseline: R08-A full source package.  
Scope: transactional RXDefrag state/counter handling across HTT RX refill and ring/index ownership commit.

## Finding

R08-A deferred `finishNetworkRX()` and BA/rate/chained-buffer telemetry until the HTT completion had been refilled and the RX ring/index plus software ownership had advanced. However, `deliverNetworkRX()` still called `RXDefrag::receive()` directly against the committed per-TID entry. A fragmented completion could therefore mutate reassembly state and counters before the later refill transaction succeeded.

The most consequential case is a final fragment: `receive()` clears the active entry, copies the assembled frame to output, and increments `completed`. If the later RX index DMA synchronization fails, the completion is not committed. A retry then sees no active reassembly entry and rejects the continuation, losing the MSDU. A first-fragment retry could also double-count `waiting` even though it restarted the same first fragment.

## Changes

1. `RXDefrag` now has an explicit `beginTransaction()`, `commitTransaction(ConnectionState&)`, and `cancelTransaction()` boundary.
2. The currently affected TID entry is copied into a dedicated per-device pending entry (2384 bytes on the host ABI measured here); committed entries are not changed while the HTT completion is speculative.
3. Defrag `completed`, `waiting`, `rejected`, `timeouts`, `duplicates`, and Fragment drop accounting are staged as deltas and become visible only on commit.
4. `serviceHTTRxOne()` begins the transaction before delivery staging, cancels it on post-begin RX buffer/refill/address/ring/index failures, and commits it only after ring/index publication and software ownership advancement.
5. `finishNetworkRX()` remains after defrag commit and the R08-A DMA ownership commit. No DMA mapping is released or ownership rule weakened.
6. Direct standalone `RXDefrag::receive()` callers remain supported when no transaction is active; existing pipeline tests continue to exercise that API.
7. Updated the extracted `serviceHTTRxOne()` host fixture to match production. Updated the Network RX fixture to model the current Ethernet adapter batch/link APIs, and migrated the stale PHY test helper calls in `test_rx_pipeline.cpp` to the current snapshot/result API.

## Transaction contract

- A single HTT RX completion stages one TID entry. The RX completion is an MPDU (or its associated MSDU chain), so all defrag state mutations for that completion must use the same TID. A second TID within the same transaction is rejected rather than silently overwriting another pending entry.
- A successful DMA/ring/index/software ownership commit applies the pending entry and counters exactly once.
- Any refill or publication failure cancels the pending entry/counters. A retry starts from the previously committed reassembly state.
- A consumed but malformed fragment commits the rejection/drop accounting and any intended active-entry invalidation only after the DMA completion itself commits.
- `poll()` remains WorkLoop-serialized and operates on committed entries; it is not run concurrently with `serviceHTTRxOne()` under the current service model.

## Validation

- `python3 -m pytest -q`: **249 passed, 26 subtests passed**.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: **249 tests passed**.
- Host stack boundary checks: passed at 16 KB; O0 maximum measured frame 1280 bytes, O2 1024 bytes.
- `tests/test_rx_pipeline.cpp`: C++17, `-O2 -Wall -Wextra -Werror`, ASan/UBSan — passed. Includes first-fragment cancellation, final-fragment cancellation/retry, staged completion/waiting counters, and staged rejection/drop accounting.
- `tests/test_network_rx.cpp`: C++17, `-O2 -Wall -Wextra -Werror`, ASan/UBSan — passed.
- `tests/test_rx_refill.cpp`: C++17, `-O2 -Wall -Wextra -Werror`, ASan/UBSan — passed, including R08-A index-sync failure and 2200-cycle refill coverage.
- `sh -n scripts/run-tests.sh`: passed.
- `PERFORMANCE_ONLY=1 sh scripts/run-tests.sh` ran the Python suite and early Host targets successfully, then exceeded the 300-second execution window during the PLL memory batch, before reaching its RX-specific targets. It is not claimed as a complete runner pass; the three RX C++ targets above were compiled and executed separately.

## Explicit non-claims and remaining work

- No macOS Kext build or symbol check was run.
- No Kext load, IOKit runtime, real PCIe/DMA timing, or physical QCA hardware test was run.
- This stages RXDefrag entry/counters, not every possible decoder-side diagnostic or `_rxBatch` side effect. R08-A already ensures the network batch is not published until the completion commits; further work should audit all pre-commit telemetry and error accounting.
- The single-TID-per-completion assumption must remain aligned with the HTT completion/fragment semantics for the supported firmware. If a supported firmware variant can place multiple TIDs in one completion, the transaction storage must be extended rather than relaxing the guard.
- The recovered R07-Z/R08-A source chain is not byte-identical to the earlier missing build-validated archive. Rebuild this exact package on the target Mac before loading.
