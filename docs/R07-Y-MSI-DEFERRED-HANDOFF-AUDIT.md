# R07-Y — MSI deferred handoff and WorkLoop audit

Date: 2026-12-22
Baseline: recovered R07-X source line (restructured archive + cumulative R07-U, V, W and X patches).
Scope: production-path review and host regression coverage. No production C++ behavior changed.

## Reviewed path

1. `runtimeIRQFilter()` enters the interrupt-depth scope and serializes IRQ state/MMIO through `_runtimeIRQLock`.
2. For MSI, a repeated filter callback is short-circuited only when `_runtimeIRQWakePending` is already true. This is the deferred-wake coalescing path.
3. `_runtimeIRQWakePending` is set when the filter's device-mask transaction returns `AccessResult::Deferred`. Other non-granted outcomes remain fail-closed through `_runtimeIRQMaskFailed` and the WorkLoop teardown path.
4. `runtimeIRQAction()` revalidates owner/source/runtime/armed/power state, obtains the full device mask in WorkLoop context, ACKs CE causes, services runtime work, then checks pending RX/CE state.
5. If work remains, the target stays masked and a bounded timer continuation is scheduled. The deferred-wake obligation remains latched until a successful device unmask/readback; stop clears it as part of disarm.

## Findings and limits

- Deferred MSI repeats are explicitly coalesced before another BAR transaction while `_runtimeIRQWakePending` is set.
- The normal `Granted` mask path does not set `_runtimeIRQWakePending`. Therefore this source does not itself prove software coalescing of multiple MSI Filter invocations that occur before the WorkLoop Action. The host harness now records this distinction rather than assuming IOKit merges Actions.
- A host test can call Filter and Action methods in chosen orders, but it cannot establish `IOFilterInterruptEventSource` scheduling/coalescing behavior, provider interrupt masking, MSI delivery ordering, or whether an already-pending Action is merged by the target WorkLoop.
- The existing source serializes Filter-side mask operations and WorkLoop-side `maskRuntimeWorkerIRQ()` using `_runtimeIRQLock`. It does not make all of `runtimeIRQAction()` atomic against every provider callback.
- No evidence in this environment establishes real QCA MSI delivery semantics or callback quiescence during teardown.

## Regression coverage added

- A C++ host case invokes two normal granted MSI Filter callbacks before Action and verifies the source-level behavior: both are accepted, counted, and can lead to two Action invocations. This is not asserted to be a hardware duplicate; it is an explicit model of two callbacks.
- A Python wiring suite checks the deferred-only pending latch, short-circuit placement before another BAR transaction, clear-after-unmask ordering, stop clearing, and mask-before-ACK/service ordering.

## No production policy change

No production C++ code changed. No new pending latch, event-source disable, ACK policy, MSI mask, INTx ownership, PM policy, or DMA teardown behavior was introduced. A new coalescing latch would require verified IOKit filter/action semantics and hardware evidence before changing production behavior.

## Validation performed

- `python3 -m pytest -q`: 227 passed, 26 subtests passed before this R07-Y test file was added. Re-run after addition is recorded in the delivery report.
- `WORKER_ONLY=1 sh scripts/run-tests.sh`: reached and passed the production `runtime_irq` ASan/UBSan host test, then the overall script was terminated later in the broader worker suite. It is not reported as a complete pass.
- macOS Kext build, Kext load, IOKit runtime, and physical MSI stress tests were not run.

## Required macOS validation

1. Record `Ath10kRuntimeIRQAutoDisable`, provider type, and IRQ mode on the target machine.
2. Under sustained RX/TX, correlate Filter observations, Action executions, timer continuations, CE status, and unmask/readback events.
3. Exercise repeated runtime start/stop and sleep/wake while MSI traffic is active.
4. Verify whether the event source auto-disables and how multiple accepted Filter callbacks map to WorkLoop Action executions. Do not infer this from host mocks.
5. Confirm no Action accesses Runtime resources after the source is disabled/removed and the WorkLoop is dismantled.
