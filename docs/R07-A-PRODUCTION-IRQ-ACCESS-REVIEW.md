# R07-A — Production IRQ/MMIO access review

**Baseline:** `Ath10kMac-R07-full-source-PCH-fix-20261221.zip` (the user's macOS x86_64 build-validated source baseline)
**Scope:** source audit, host-test corrections, and test-runner maintenance only.
**Production driver behavior:** unchanged.

## 1. Production call chain inspected

- `prepareRuntimePower()` installs `runtimeMMIOBegin/runtimeMMIOEnd` into `Ath10kRegisterIO`.
- `runtimeIRQFilter()` acquires `_runtimeIRQLock` with interrupts disabled.
- The INTx cause read and `maskRuntimeWorkerIRQLocked()` call `_regs.read32/write32()` while the IRQ lock is held.
- The RegisterIO hook then acquires `_runtimeWakeLock` using `IOSimpleLockLockDisableInterrupt()` and may call `RuntimePowerState::wake()`.
- `runtimeIRQAction()` assumes the primary filter has already masked the device. It checks `_runtimeIRQMaskFailed`, acknowledges CE1–CE3, services runtime work, then rearms the device.

## 2. Confirmed production risk

The primary filter currently uses the ordinary boolean RegisterIO hook. It therefore cannot distinguish:

- inability to obtain `_runtimeWakeLock` without waiting;
- runtime target asleep / bounded wake timeout;
- PM gate denial;
- actual MMIO or device failure.

The hook currently uses `IOSimpleLockLockDisableInterrupt()` and an interrupt-specific 200 µs wake budget. This is bounded, but it is still a spin/wake attempt in primary interrupt context. The filter collapses a failed mask into `_runtimeIRQMaskFailed`; the action then tears down WMI runtime with `runtime-irq-mask`.

The current lock order is `_runtimeIRQLock` → `_runtimeWakeLock`. No reverse nested acquisition was found in the reviewed paths. The existing posted-write mask/unmask sequences must remain ordered and intact.

## 3. Why production integration is deliberately deferred

Changing the hook to a no-wait try-lock alone is unsafe:

- For MSI, a positively identified device interrupt can request the WorkLoop action, but the action must establish a device-side mask before CE acknowledgement/service if the filter did not.
- For shared INTx, a cause read that cannot complete cannot establish that this device asserted the line. Claiming it anyway can steal another device's interrupt; returning false may leave delivery dependent on provider/controller retrigger semantics.
- IOKit headers describe generic filter/action behavior but do not establish macOS 15.8.3 behavior for this PCI provider, nor MSI/INTx pending/replay semantics.
- `runtimeIRQAction()` currently assumes the filter already masked the device. A safe deferred handoff therefore needs a coordinated filter + action change, not an isolated RegisterIO API edit.

No undocumented `signalInterrupt()` workaround is introduced. Its documented SoftDMA use requires the hardware interrupt condition to have been cleared first.

## 4. Invariants for the eventual production patch

1. Keep `_runtimeIRQLock` → `_runtimeWakeLock`; never introduce the reverse order.
2. Primary filter must not block, spin-wait, poll SOC_WAKE/RTC_STATE, allocate, DMA-sync, or service CE rings.
3. Carry typed access outcomes (`Granted`, `Deferred`, `Denied`, `Fault`) through the MMIO boundary; preserve ordinary-call compatibility.
4. A `Deferred` result must not be treated as a hardware fault or trigger teardown by itself.
5. Before CE acknowledgement/service, the WorkLoop must confirm device-side masking.
6. Preserve the exact mask sequence: PCIe interrupt enable clear, interrupt clear, CoreCtrl notification-bit clear, posted-write readback and zero verification.
7. Preserve the exact unmask sequence and readback validation.
8. Keep MSI and shared INTx decisions distinct; never claim an unverified shared interrupt.
9. Keep PM blocking, stop/free, DMA quarantine, and resource-retention behavior fail-closed.
10. Do not map the host model's PM resume state to production system PCI wake; current production policy requires full driver restart/rematch.

## 5. Test and maintenance changes in this increment

- Removed the obsolete `test_rx_reserve.cpp` device mock from the host runner. It targets retired RX-reserve APIs and fails to compile against the current production interface. The current `test_rx_reserve_runtime.cpp` remains enabled and tests the production `Ath10kRXReserveRuntime` class.
- Fixed two RX-reserve wiring tests in `test_adapter_wiring.py` that were accidentally dedented to module scope while still accepting `self`; pytest treated `self` as a missing fixture and skipped them in unittest discovery. Both are now methods of the test class.
- No production `.cpp`/`.hpp` implementation was changed.

## 6. Verification

Passed:

- `python3 -m pytest -q tests`: **169 passed, 26 subtests passed**.
- `python3 -m unittest discover -s tests -p 'test_*.py'`: **169 tests passed**.
- `sh -n scripts/run-tests.sh`.
- `test_runtime_mmio_policy.cpp`: C++17, `-Wall -Wextra -Werror`, ASan/UBSan.
- `test_runtime_irq_handoff.cpp`: C++17, `-Wall -Wextra -Werror`, ASan/UBSan.
- `test_runtime_irq.cpp`: C++17, ASan/UBSan.
- `test_runtime_power.cpp`: C++17, ASan/UBSan.

The full `scripts/run-tests.sh` was attempted. Its first run stopped on the obsolete RX-reserve mock; after removing that stale target, the run passed the Python suite and the early C++ targets (including MMIO policy, IRQ handoff, and production Runtime IRQ) but exceeded the execution window later in the runner. It is **not** reported as a full-suite pass.

No macOS Kext build was run in this environment. The previous user-confirmed macOS build/symbol-check result remains the baseline evidence; this increment still requires the user to rebuild the updated source. No Kext load or physical QCA hardware test was performed.
