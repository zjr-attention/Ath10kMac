# P0 remediation status — 2026-12-29

**Overall: NOT COMPLETE.** This note distinguishes implemented changes from remaining release blockers.

## P0-01 — runtime wake/interrupt lock

Implemented in this revision:
- `runtimeMMIOBegin()` no longer calls `RuntimePowerState::wake()`, polls RTC/SOC_WAKE, or delays while holding `_runtimeWakeLock` with interrupts disabled.
- If the target is unexpectedly asleep, the hook releases the lock and returns `Deferred`.
- Target idle sleep is hard-disabled in `Ath10kRuntimePower.hpp`; the Makefile no longer exposes an opt-in override.
- `finishRuntimePower()` no longer tries to wake/poll under the lock during teardown. An unexpected asleep state fails closed and allows existing DMA quarantine logic to protect mappings.

Trade-off: PCIe target idle sleep is unavailable. Radio/802.11 power-save negotiation is separate. A lock-free asynchronous wake state machine is future work before re-enabling target idle sleep.

## P0-02 — DMA allocation and HTT fault recovery

Implemented in this revision:
- `htt-refill-allocation` is retryable for the existing bounded `kRuntimeStateRetryMs` interval (1 second).
- This retry is safe for this specific path because RX refill is transactional: replacement descriptors and producer index are not published until all replacement buffers are allocated/synchronized; partial host-owned allocations remain available for the next attempt; the RX batch/defrag transaction is aborted on failure.
- DMA sync, invalid address, ring sync/index sync, duplicate ID, and ownership-integrity errors remain fatal/fail-closed. They must not be converted to packet drops without a proven ownership recovery.

Remaining: preallocated DMA reserve pool, broader error taxonomy, safe drop paths for packet-local malformed frames, and controlled device/firmware reconnect policy. This P0 item is therefore only partially remediated.

## P0-03 — Stack Protector

Not implemented. `Makefile` still uses `-fno-stack-protector`. The current environment is Linux and does not provide Apple's `xcrun`/KEXT linker or a loadable macOS kernel environment. The repository's symbol checker intentionally rejects unresolved stack-check runtime probes. Enabling `-fstack-protector-strong` without confirming the target kernel's exported guard/fail symbols and successful KEXT load could produce an unloadable driver.

Required to close: on a supported macOS build host, test the exact Apple Clang + SDK + deployment target; inspect `nm -m` output; confirm canary symbols resolve to supported kernel exports or a properly seeded KEXT-local implementation; run KEXT link, symbol validation, load/unload, and parser stress tests. Do not mark complete before all pass.

## Validation performed in this environment

- Python test suite: 327 tests passed before the new P0-specific static tests were added.
- Runtime PCIe power host regression: passed after the wake-lock changes.
- Runtime power source-contract tests: passed.
- Full `scripts/run-tests.sh` did not complete within the execution window; it was terminated after the runtime-power regression.
- Native macOS KEXT build/load and QCA9377 hardware tests: not run (`xcrun` unavailable on this Linux host).

**Release gate:** P0 is not complete until P0-02 reserve/recovery work and P0-03 native stack-protector validation are complete.
