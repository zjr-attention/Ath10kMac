# M1-05 Follow-up: Callback Ownership and Teardown Boundary Review

Date: 2026-12-30
Baseline: Library `Ath10kMac.zip`, version 3 (1654 entries; ZIP CRC verified before review).
Status: Source audit follow-up only. No production C++ changes in this update.

## Scope inspected

- `src/kext/Ath10kPCIDevice.cpp`: `stop()`, `free()`, `prepareWMIRuntime()`, `releaseWMIRuntime()`.
- `src/runtime/Ath10kRuntime.cpp`: RX Reserve setup, timer trampoline, `pauseRXReserve()`, `releaseRXReserve()`, Runtime IRQ setup.
- `src/runtime/Ath10kRXReserveRuntime.hpp`: `drain()`, `releaseHandles()`, timer scheduling.
- `src/network/ethernet/Ath10kNetwork.cpp`: controller WorkLoop and output queue.
- `src/control/Ath10kUserClient.cpp`: retained control request pattern.

## Confirmed source facts

1. `stop()` and `free()` call `releaseWMIRuntime()` and `releaseRXReserve()` but both are `void`; neither caller can branch on a failed drain.
2. `releaseWMIRuntime()` invokes `_wmiWorkLoop->runAction(controlWMIRuntime, ...)` without checking its result, then cancels/removes/releases timer, IRQ event source, locks, and WorkLoop.
3. `releaseRXReserve()` does check `pauseRXReserve()`. If its WorkLoop barrier fails, it returns before releasing reserve handles/context. However, its `void` API does not propagate that failure to `stop()` or `free()`.
4. `stop()` and `free()` continue with interface detach, DMA release (when `preparePowerTeardown()` returned true), BAR unmap, PCI close, and superclass teardown regardless of the WMI/RX Reserve drain results.
5. RX Reserve Timer EventSource owner is `Ath10kRXReserveTimerContext`; that context stores `Ath10kPCIDevice *device` as a non-owning pointer. The callback reads it and calls into the device. Clearing the pointer after a successful barrier is safe only if the barrier contract truly excludes in-flight callback execution.
6. WMI Timer and Runtime IRQ EventSource are created with `this` as owner. They therefore have a separate callback-owner lifetime from RX Reserve's context and separate drain/removal requirements.
7. RX Reserve has its own IOWorkLoop. WMI/runtime work is serialized on `_wmiWorkLoop`; a successful barrier on one loop cannot establish quiescence of the other.
8. `controlRequest()` provides an existing local pattern: it retains the device across gated actions and the out-of-gate termination operation. This does not automatically solve event-source callback entry races because a callback must not dereference an unprotected owner merely to acquire its first retain.

## Important correction to prior assumptions

A single `CALLBACKS_DRAINED` boolean is insufficient unless it represents successful quiescence of every independent callback domain:

- controller/network WorkLoop actions and output queue;
- WMI timer and Runtime IRQ event source on `_wmiWorkLoop`;
- RX Reserve timer on its dedicated WorkLoop;
- any PM notification or deferred-probe callback that can touch the device or MMIO.

Likewise, `_dmaQuarantine` protects hardware DMA ownership; it does not by itself keep the C++ device object, callback context, locks, or EventSource owners alive.

## Required design before production edits

### A. Separate callback owner from device lifetime

Use independently retained callback context objects for WMI Timer, Runtime IRQ, and RX Reserve Timer. A context must provide an atomic/locked admission gate and an in-flight callback count. Callback entry must acquire a context-owned lease before obtaining the device pointer. Teardown closes admission, synchronously drains the relevant WorkLoop/EventSource, waits for in-flight leases to reach zero, then detaches the device pointer and releases the context.

A failed drain must leave the context independently alive and must not permit callbacks to enter device code. Do not rely on setting a raw pointer to null as a substitute for protecting a callback that already loaded the old pointer.

### B. Explicitly report teardown phase results

Replace `void` teardown helpers with structured results (or an equivalent explicit state) distinguishing:
- callback admission closed;
- each WorkLoop barrier succeeded/failed;
- each EventSource removed;
- callback leases reached zero;
- hardware DMA quiescence verified;
- DMA released;
- BAR unmapped / PCI closed.

The caller must not treat `preparePowerTeardown()` success as proof that software callbacks have drained.

### C. Define IOKit stop/free failure semantics

`stop()` and especially `free()` cannot simply `return` early and assume the object remains alive. The design must establish a lifetime anchor before asynchronous work can reference the device. On a drain failure, retain a minimal independent owner/context and quarantine dependent resources; avoid callbacks into the device. Confirm the exact IOKit `OSObject`/`IOService` retain/free contract for the supported SDK before implementing any intentional retention strategy.

### D. Preserve dependency order

1. Close new callback admission and disable network/user-client entry points.
2. Drain controller/network WorkLoop actions and output queue.
3. Drain WMI WorkLoop, then remove WMI Timer and Runtime IRQ EventSource.
4. Drain RX Reserve WorkLoop, then remove its Timer and release reserve packets/lock.
5. Confirm all callback leases are zero.
6. Quiesce hardware and verify bus mastering/DMA ownership independently.
7. Release DMA mappings, then unmap BAR and close PCI.
8. Release callback contexts and final owner references.

The exact order between software callback drains and PM/hardware quiesce must be validated against the existing power-state protocol; the list above is a dependency checklist, not permission to reorder PM operations blindly.

## Required failure-injection matrix

- WMI `runAction()` fails before action entry.
- RX Reserve `runAction()` fails before barrier action entry.
- A callback is in flight while stop begins.
- Callback attempts rearm after admission closes.
- Controller WorkLoop action races stop.
- Partial EventSource allocation / `addEventSource()` failure.
- EventSource removal failure (if API reports one) and repeated removal.
- Repeated stop, stop followed by free, partial initialization followed by free.
- DMA quiesce succeeds while software drain fails, and vice versa.
- Verify no callback touches device/MMIO after device teardown begins; verify no DMA/BAR release while a consumer can still access it.

## Acceptance criteria

M1-05 remains OPEN until:
- all independent callback domains have explicit owners and admission/drain semantics;
- failed barriers propagate to a safe lifetime/quarantine strategy;
- production-method tests cover failure and concurrent callback cases under ASan/UBSan where host-compatible;
- the actual macOS Kext compiles against the supported SDK;
- hardware validation covers repeated stop/rematch and normal shutdown.

## Current disposition

No production source changes were made in this follow-up. This document records confirmed code paths and the design constraints needed to avoid an unsafe partial fix. M1-06 sleep/wake remains suspended.

## 2026-12-30 teardown result propagation hardening

Implemented in this source revision:

- `releaseWMIRuntime()` now returns `bool`. It checks the WorkLoop `runAction()` barrier and both timer/Runtime-IRQ `removeEventSource()` results. On any failure it returns before releasing the corresponding event source, lock, or WorkLoop.
- `releaseRXReserve()` now returns `bool`. `Ath10kRXReserveRuntime::releaseHandles()` checks `removeEventSource()` and preserves the timer, WorkLoop, and lock if detachment fails.
- `prepareWMIRuntime()` rolls back timer creation/add failures through the same release path. RX Reserve preparation aborts a retry if a previous partial resource set cannot be drained; failed rollback sets DMA quarantine.
- `stop()` now treats any unverified DMA release, WMI drain failure, RX Reserve drain failure, or DMA quarantine as a terminal service quarantine. It self-retains and returns before BAR unmap, PCI close, DMA object release, or rematch. This deliberately favors a bounded service/resource leak until reboot over freeing callback owners or DMA state whose quiescence is unproven.
- The self-retain is not an automatic retry mechanism. Because `_dmaQuarantine` is sticky and the service may still be referenced by provider callbacks, this path is intentionally terminal for that device instance.

Validation:

- Python suite: 334/334 passed.
- RX Reserve production Runtime C++ host test: passed with ASan/UBSan, including injected `removeEventSource()` failure and successful retry of handle release after the failure is cleared.
- Focused production C++ regressions passed with ASan/UBSan: `runtime_irq`, `dma_policy`, `rx_rate`, `irq_fallback`, `target_init_irq`, `pll`, `pll_memory`, and `wmi_runtime`.
- Full `scripts/run-tests.sh` did not finish within the available execution window; it timed out after the RX Reserve test and before the remaining unrelated C++ suite.
- Native Kext build was attempted and stopped at `xcrun: not found`; this Linux environment has no Apple SDK toolchain. No deployable Kext was produced.

This hardening closes failure propagation for WMI/RX event-source teardown, but M1-05 is not marked deployment-ready until the full native macOS build and remaining lifecycle tests pass.
