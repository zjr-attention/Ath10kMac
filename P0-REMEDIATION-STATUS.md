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

Feasibility validated on this host; **not enabled by default** (default build is byte-for-byte the same flags as before).

Verified in this revision:
- `Makefile` gained an opt-in knob: `STACK_PROTECTOR=0` (default) keeps `-fno-stack-protector`; `STACK_PROTECTOR=1` compiles with `-fstack-protector-strong`. `-fno-stack-check` is unchanged and is still evaluated separately.
- The running kernel exports both canary symbols: `xcrun nm -m /System/Library/Kernels/kernel` reports `___stack_chk_fail` (external `__TEXT,__text`) and `___stack_chk_guard` (external `__DATA,__common`).
- With `STACK_PROTECTOR=1` the KEXT compiles, links, and produces the expected two kernel-resolved imports; `xcrun otool -tV` shows 140 `___stack_chk_fail` failure branches over 486 text symbols. Binary growth is ~17.5 KB (2 483 264 → 2 500 832 bytes) at `-O2` debug-log level 3.
- `scripts/check-kext-symbols.py` now accepts exactly `___stack_chk_fail` / `___stack_chk_guard` **only** under `--allow-kernel-canary`, which the Makefile passes only when `STACK_PROTECTOR=1`. Weak imports, `___chkstk_darwin`, and any other undefined stack symbol stay rejected; the default build's checker invocation is unchanged.
- `make kext-variant STACK_PROTECTOR=1` completes with the symbol gate green; `./scripts/build-kext.sh debug` (default) still builds and passes the strict gate.

Still required before closing P0-03:
- Load proof on hardware. Runtime load was attempted with a minimal probe KEXT (`com.ath10k.stackcanary.probe`, no `IOKitPersonalities`, built with `-fstack-protector-strong`) via `kextutil` / `kextload` / `kmutil load -z`: the system refused with `KMErrorDomain Code=28 "requires a reboot"`. That is the kernel-collection policy on this OS (macOS 26), not a canary failure — no kext can be loaded out-of-tree at runtime here. The load test therefore has to go through the OpenCore boot-time injection path and a reboot, which needs explicit owner approval.
- Confirm the same exports exist on the minimum supported kernel (`-mmacosx-version-min=11.0`); only the running kernel was inspected here.
- Decide whether `STACK_PROTECTOR=1` becomes the default, then keep `scripts/run-tests.sh` and the release packaging gate in sync.
- Add the hostile-input parser corpus (truncated/oversized TLVs, integer overflow, fixed stack arrays) that the plan requires alongside canaries.

Do not mark P0-03 complete until the load test passes on hardware.

## Validation performed in this environment

- Python test suite: 327 tests passed before the new P0-specific static tests were added.
- Runtime PCIe power host regression: passed after the wake-lock changes.
- Runtime power source-contract tests: passed.
- Full `scripts/run-tests.sh` did not complete within the execution window; it was terminated after the runtime-power regression.
- Native macOS KEXT build/load and QCA9377 hardware tests: not run (`xcrun` unavailable on this Linux host). Superseded by the 2026-12-30 environment update below.

**Release gate:** P0 is not complete until P0-02 reserve/recovery work and P0-03 native stack-protector validation are complete.

## 2026-12-30 environment update — native toolchain unblocked

The earlier "Linux host without `xcrun`" blocker no longer applies to this workspace: Xcode 26.3 (`xcrun` 72) is installed and `MacOSX.sdk` ships `Kernel.framework` headers plus `libkmod.a` from the vendored `MacKernelSDK`.

- `./scripts/build-kext.sh debug` completes: all objects compile with `-arch x86_64 -mmacosx-version-min=11.0 -fapple-kext`, the KEXT links, and `scripts/check-kext-symbols.py` reports no unresolved stack runtime probes. Output: `build/debug/Ath10kMac.kext`.
- Python host suite: 334/334 passed (ASan/UBSan C++ suite not re-run in this pass).

Consequences: the native KEXT compile/link/symbol gate is now reproducible on this host, and the P0-03 experiment itself was executed — see the P0-03 section for the verified canary exports, the opt-in `STACK_PROTECTOR` knob, and the remaining load test. P0-03 stays open until that load test passes; M1-05 still needs its callback-owner work plus stop/free/rematch evidence on hardware.
