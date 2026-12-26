# R07-D — MSI no-wait MMIO and deferred worker handoff

## Scope

This change adds a strictly no-wait MMIO admission path for the MSI filter and
moves deferred MSI masking into the work-loop action. INTx is intentionally not
converted: it is a shared-line path and must establish device ownership before
claiming the interrupt.

## SDK evidence

The vendored `MacKernelSDK/Headers/IOKit/IOLocks.h` declares
`IOSimpleLockTryLock`. Its contract is immediate acquisition only: true means
the lock was acquired; false means it was held. The same header documents
`IOSimpleLockLockDisableInterrupt` as spin-waiting. The declaration is included
through IOKit lock headers and uses `ml_set_interrupts_enabled`, also declared
by the SDK's `machine/machine_routines.h`.

This establishes API availability and documented lock semantics in the
vendored SDK. It does not establish exact scheduling, interrupt replay, or
provider behavior on the user's macOS 15.8.3 machine.

## Production behavior

When `runtimeMMIOBegin` is entered from the MSI filter (`_interruptDepth != 0`
and `_irqMessaged`):

1. Disable local interrupts and attempt `IOSimpleLockTryLock(_runtimeWakeLock)`.
2. If contended, restore the prior interrupt state and return `Deferred`.
3. If PM policy denies access, unlock/restore and return `Denied`.
4. If the runtime target is not already awake, unlock/restore and return
   `Deferred`. The filter never sends SOC_WAKE or polls RTC_STATE.
5. If already awake, retain the lock across the BAR transaction and return
   `Granted`; the normal access-end callback releases it and restores interrupt
   state.

INTx does not use this path. Its existing cause-read and bounded wake behavior
remain unchanged so a shared interrupt is not claimed based on an unverified
cause read.

The MSI filter consumes typed results from the target-mask sequence. `Deferred`
means the vector is known to be this device's MSI, so the filter schedules the
work-loop action without setting the permanent mask-failure flag. `Denied` and
`Fault` remain fail-closed. A partially completed mask sequence is retried by
the worker as a complete idempotent mask transaction.

A per-device `_runtimeIRQWakePending` bit coalesces repeated MSI filter callbacks
through worker service and any timer continuation. It is cleared only after
the final device unmask succeeds or the IRQ source is stopped, preventing a
second filter from queuing duplicate work while the first action is servicing.

The work-loop action now calls `maskRuntimeWorkerIRQ()` before CE HostIS ACK.
That operation runs outside interrupt context, can perform the normal bounded
wake, and must verify the complete device-side mask before the action touches
CE status or services queues. The existing unmask posted-write readback and
rearm ordering are unchanged.

## Locking invariants

- Filter lock order remains `_runtimeIRQLock` then `_runtimeWakeLock`.
- The MSI wake-lock attempt is try-only; it cannot spin behind a worker.
- Local interrupts are disabled before the try-lock, preventing same-CPU
  interrupt re-entry while this CPU owns the wake lock.
- A successful try-lock retains the lock until `runtimeMMIOEnd`.
- A failed try-lock restores the exact prior interrupt state and does not call
  the end callback.
- The worker acquires `_runtimeIRQLock` then uses the ordinary wake-lock path,
  preserving the established lock order.
- CE ACK/service is forbidden until worker-side device masking succeeds.
- DMA quarantine, CE ring ownership, and the data path are unchanged.

## Validation and limitations

- Host `test_runtime_irq.cpp` covers Deferred MSI filter result, no mask-failure
  poisoning, worker retry, mask-before-service, and subsequent rearm.
- The host test uses a typed-result mock; it does not execute the real IOKit
  `IOSimpleLockTryLock` implementation or model hardware interrupt replay.
- Python suite: 169 pytest tests and 26 subtests passed; unittest: 169 passed.
- `WORKER_ONLY=1 sh scripts/run-tests.sh` passed through `pll`; execution timed
  out during `pll_memory`, so the full runner is not certified complete.
- No macOS Kext build, Kext load, or physical MSI/INTx hardware test was run in
  this environment. The user must rebuild on macOS before loading this package.

## Follow-up

1. Build and symbol-check on the target macOS/Xcode environment.
2. On hardware, verify MSI filter deferral while the target is asleep and while
   `_runtimeWakeLock` is contended; confirm the worker masks before CE ACK.
3. Verify interrupt delivery/replay under repeated MSI arrivals during mask,
   service, and rearm.
4. Keep INTx on its existing path until shared-line cause-read behavior can be
   validated independently.
