# R07-X — Runtime IRQ lifecycle audit

Date: 2026-12-22
Baseline: R07-W full source package
Scope: static lifecycle review of Filter Event Source, WorkLoop Action, timer, and lock teardown.

## Findings

1. `stopRuntimeWorkerIRQ()` first clears `_runtimeIRQArmed` and `_runtimeIRQWakePending` while holding `_runtimeIRQLock`, then disables the Event Source. The filter uses the same lock while checking armed state, classifying INTx ownership, and applying the device-side mask. This serializes the filter's critical section against disarm; it does not prove hardware interrupt delivery has ceased at the PCI provider.
2. `runtimeIRQAction()` revalidates the owner/source identity, runtime-active state, armed state, and power gate before touching runtime state. It executes on the WorkLoop path; it is not an independent teardown thread.
3. `endWMIRuntime()` calls `stopRuntimeWorkerIRQ()` but deliberately leaves the Event Source allocated and attached. This supports a disabled, reusable source until final release; it is not a leak by itself.
4. `releaseWMIRuntime()` serializes through `runAction(controlWMIRuntime, ...)`, cancels/disables/removes the timer, disarms the IRQ source, removes/releases the IRQ source, then frees the IRQ lock and WorkLoop. The lock outlives the Event Source that uses it. This source-order check does not independently establish that `removeEventSource()` synchronously drains all provider callbacks.
5. In the PM-stop path, `_pmStopping` makes the control action a no-op. The `runAction` call is issued before timer cancellation and source removal; the intended ordering is to serialize with WorkLoop activity before dismantling its event sources. Whether this also drains every already-delivered interrupt Filter callback depends on target IOKit/provider semantics and must be confirmed on macOS.

## No production policy change

No production C++ changes were made. In particular, this audit does not add a second lock, alter MSI deferred handoff, change shared INTx ownership, change CE acknowledgement, or change DMA quarantine behavior. Those changes would require evidence about IOKit/provider semantics and hardware delivery.

## Host regression coverage

`tests/test_runtime_irq_lifecycle.py` statically guards:

- disarm-before-disable ordering;
- filter lock coverage of ownership and mask decisions;
- Action source/runtime revalidation;
- WorkLoop serialization and timer/Event Source/lock teardown ordering;
- separation between runtime stop and final object release.

These are source-order contracts, not a simulation of IOKit scheduling or PCI interrupt delivery.

## Required macOS validation

1. Exercise repeated runtime start/stop and PM sleep/wake with MSI.
2. Repeat with shared INTx where supported; record provider interrupt type and Event Source auto-disable metadata.
3. Trigger stop while runtime traffic is active; verify no Action runs after Event Source removal and no callback accesses a freed lock/source.
4. Repeat teardown after partial initialization (timer-only, IRQ source allocated but not attached, IRQ source attached but not armed).
5. Capture kernel logs and IORegistry properties; distinguish observed behavior from inferred WorkLoop ordering.

No claim is made that these runtime tests have been performed in this environment.
