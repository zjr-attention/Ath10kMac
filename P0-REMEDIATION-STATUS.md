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

Closed on 2026-12-31:

- **Preallocated DMA reserve pool — already present, now recorded here.** `Ath10kRXReserveRuntime.hpp` owns a bounded pool of `Ath10k::kRXReserveCapacity` preallocated packets with a low-water refill timer, `hits/misses/refills/failures` accounting and a WorkLoop barrier drain; `take()` still falls back to a direct allocation on a miss, so a drained reserve degrades to bounded backpressure instead of a runtime stop. Covered by `tests/test_rx_reserve.cpp` and `tests/test_rx_reserve_runtime.cpp`.
- **Broader error taxonomy — implemented.** `Ath10kConnection.hpp` now has one explicit `RuntimeFaultEntry` table plus `classifyRuntimeFault()`, and `runtimeStateErrorRetryable()` / `associationLevelError()` are thin wrappers over it. Classes are `deferred-retry` (CE snapshot/index lag or a transaction that never handed buffers to the device), `association` (link-only failure that must keep the runtime), and `fatal` (DMA/ring/ownership uncertainty). An unregistered reason classifies as `fatal`, so a new error code can never become retryable by accident. Every runtime stop now logs `fault=<class>`, `tests/test_connection.cpp` asserts table uniqueness plus the fail-closed default, and `tests/test_p0_remediation_contract.py` pins the table as the only source of truth.
- **Safe drop paths for packet-local malformed frames — verified, no code change needed.** Malformed WMI/HTT TLVs, malformed RX indications and per-frame security/replay failures were already converted into packet-level drops (`rxBatchDrop` → `rxDrop` with a reason, staged inside the RX batch transaction so a dropped MPDU cannot corrupt credit or ownership bookkeeping) instead of returning a runtime error. Fatal returns in the same functions are only the DMA/ownership checks (`htt-rx-buffer-id`, `htt-rx-duplicate-buffer`, `htt-paddr-*`). Evidence: `tests/test_hostile_input.cpp`, `tests/test_rx_refill.cpp` (malformed indications) and the new static contract in `tests/test_p0_remediation_contract.py`.
- **Controlled rebuild/reconnect policy — implemented.** `Ath10kRecoveryPolicy.hpp` holds a kext-scope budget (survives the PCI rematch that recreates the device instance): at most `kRecoveryMaxRestarts` (3) consecutive rebuilds, `kRecoveryCooldownMs` (20 s) between attempts, and the budget is returned only after a runtime stayed up for `kRecoveryStableMs` (60 s). `requestDeviceRestart()` refuses inside the cooldown or after the budget is spent (fail-closed, `Ath10kRecoveryPhase=recovery-cooldown|recovery-exhausted`), and a failed IOService termination keeps its charge so retrying termination neither waits for the cooldown nor consumes a second attempt. Diagnostics: `Ath10kRecoveryRestarts`, `Ath10kRecoveryExhausted`, `Ath10kRuntimeStopReason`. Tests: `tests/test_recovery_policy.cpp` and the gated `tests/test_recovery.cpp`.

Deliberate limitation: the driver does not start a rebuild on its own. Recovery stays App-triggered through the existing guarded termination/rematch path; what changed is that this path can no longer reseat the device in a loop. An autonomous post-crash rebuild would need its own owner/lifetime design and is not claimed here.

P0-02 is now fully implemented against its own acceptance criteria (transient allocation pressure no longer kills the runtime, malformed single frames are isolated, ownership uncertainty stays fail-closed, and recovery is bounded and observable). P0-03 still keeps the overall P0 gate open, so **P0 is not complete**.

## P0-03 — Stack Protector

Feasibility validated on this host and **enabled by default on 2026-12-31** (`STACK_PROTECTOR ?= 1`); `STACK_PROTECTOR=0` restores the historical `-fno-stack-protector` build.

Verified in this revision:
- `Makefile` knob: `STACK_PROTECTOR=1` (default) compiles with `-fstack-protector-strong`; `STACK_PROTECTOR=0` keeps `-fno-stack-protector`.
- `-fno-stack-check` evaluated (2026-12-31) — **not the same switch as the protector, and it stays.** Apple clang's driver forwards `-fstack-check` to cc1 unless the opt-out is given (`xcrun clang -### ... -mkernel` shows `-fstack-check` only without it), and with stack checking on, any frame that reaches the 4 KiB budget emits `___chkstk_darwin` + `___chkstk_darwin_llvm_probe` plus a weak `____chkstk_darwin` import (measured: an 8 192-byte array gives 3 `chkstk` references, a 3 900-byte array gives none, so the boundary is the 4 096-byte frame budget). Those imports are exactly what `check-kext-symbols.py` rejects, so the flag is load-bearing rather than cosmetic.
- The running kernel exports both canary symbols: `xcrun nm -m /System/Library/Kernels/kernel` reports `___stack_chk_fail` (external `__TEXT,__text`) and `___stack_chk_guard` (external `__DATA,__common`).
- With `STACK_PROTECTOR=1` the KEXT compiles, links, and produces the expected two kernel-resolved imports; `xcrun otool -tV` shows 140 `___stack_chk_fail` failure branches over 486 text symbols. Binary growth is ~17.5 KB (2 483 264 → 2 500 832 bytes) at `-O2` debug-log level 3.
- `scripts/check-kext-symbols.py` accepts exactly `___stack_chk_fail` / `___stack_chk_guard` **only** under `--allow-kernel-canary`, which the Makefile passes whenever `STACK_PROTECTOR=1` — i.e. for every default build now. Weak imports, `___chkstk_darwin`, and any other undefined stack symbol stay rejected, so `STACK_PROTECTOR=0` builds keep the strict gate.
- `./scripts/build-kext.sh debug` and `release` build through `make kext-variant`, so the default builds are canary-instrumented and gated; `STACK_PROTECTOR=0 ./scripts/build-kext.sh debug` still builds and passes the strict gate.

Still required before closing P0-03:
- Load proof on hardware — **done for this machine/kernel (2026-12-31)**. The stack-protected debug KEXT (UUID `88854788-E5C0-3148-A001-4B0346386621`, 2 500 832 bytes, 140 canary branches) was injected through OpenCore and loaded after reboot: `kmutil showloaded` reports that exact UUID, the driver reached normal operation (firmware download/readback OK, en2 up with DHCP lease and default route), and the boot log contains no `stack_chk` failure or panic. Runtime out-of-tree loading is still refused with `KMErrorDomain Code=28 "requires a reboot"` on this OS, so boot-time injection is the only viable path here.
- Minimum supported kernel (`-mmacosx-version-min=11.0`) — **source-level evidence only, no macOS 11 binary inspected here.** xnu `xnu-7195.141.2` (the macOS 11 release branch) ships `libkern/stack_protector.c`, which defines `unsigned long __stack_chk_guard = 0UL;` and `void __stack_chk_fail(void)` (`panic("Kernel stack memory corruption detected")`) at file scope — the same two symbols the loader resolved on 24H241 are compiled into the kernel on that branch (https://github.com/apple-oss-distributions/xnu/blob/xnu-7195.141.2/libkern/stack_protector.c). This workspace has no Big Sur host and no KDK under `/Library/Developer/KDKs`, so it is a source-level, not binary, proof. To upgrade the evidence, run `xcrun nm -m /System/Library/Kernels/kernel | grep stack_chk` on a macOS 11 machine and expect `___stack_chk_fail` and `___stack_chk_guard` as external symbols.
- Default-flip decision — **decided (2026-12-31): `STACK_PROTECTOR=1`.** The build scripts need no extra wiring because both variants go through `make kext-variant`, which already forwards `--allow-kernel-canary`; `STACK_PROTECTOR=0` remains the documented opt-out for bisecting a canary-only regression.
- Hostile-input parser corpus — **done (2026-12-31)**: `tests/test_hostile_input.cpp`, compiled by `scripts/run-tests.sh` under ASan/UBSan, covers truncated and oversized WMI/HTT TLVs, host-memory request size wrap and 8 MiB total overflow, `WMIBSS.rsn`/rate/service-bitmap fixed-array boundaries, raw-RX length and normalization rejects, plus a deterministic mutation sweep over all four parsers.

P0-03 is now "verified and default-on": canaries build, symbolize, and load on hardware, the minimum-kernel export is supported by xnu source (binary confirmation still pending a Big Sur host), the hostile-input corpus exists, and the default build ships with `-fstack-protector-strong`. The remaining P0-03 exposure is the untested macOS 11 binary; the `-fno-stack-check` evaluation concluded that the opt-out must stay.

## Validation performed in this environment

- Python test suite: 327 tests passed before the new P0-specific static tests were added.
- Runtime PCIe power host regression: passed after the wake-lock changes.
- Runtime power source-contract tests: passed.
- Full `scripts/run-tests.sh` did not complete within the execution window; it was terminated after the runtime-power regression.
- Native macOS KEXT build/load and QCA9377 hardware tests: not run (`xcrun` unavailable on this Linux host). Superseded by the 2026-12-30 environment update below.

**Release gate:** P0 is not complete until P0-03's remaining evidence (macOS 11 binary export) is resolved.

## 2026-12-30 environment update — native toolchain unblocked

The earlier "Linux host without `xcrun`" blocker no longer applies to this workspace: Xcode 26.3 (`xcrun` 72) is installed and `MacOSX.sdk` ships `Kernel.framework` headers plus `libkmod.a` from the vendored `MacKernelSDK`.

- `./scripts/build-kext.sh debug` completes: all objects compile with `-arch x86_64 -mmacosx-version-min=11.0 -fapple-kext`, the KEXT links, and `scripts/check-kext-symbols.py` reports no unresolved stack runtime probes. Output: `build/debug/Ath10kMac.kext`.
- Python host suite: 334/334 passed (ASan/UBSan C++ suite not re-run in this pass).

Consequences: the native KEXT compile/link/symbol gate is now reproducible on this host, and the P0-03 experiment itself was executed — see the P0-03 section for the verified canary exports, the `STACK_PROTECTOR` knob (default-on since 2026-12-31) and the load test. P0-03's load test now passes; M1-05 still needs its callback-owner work plus stop/free/rematch evidence on hardware.
