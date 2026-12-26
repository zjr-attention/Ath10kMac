# R07-E — Deferred MSI lifecycle and host-model fidelity review

## Scope

This increment audits the R07-D deferred-MSI obligation from filter admission
through worker/timer continuation and stop. It deliberately does not change
MSI/INTx delivery policy or the production interrupt state machine.

## Finding: host mock cleared the pending bit too early

The production `maskRuntimeWorkerIRQ()` only verifies the complete device-side
mask. It does **not** clear `_runtimeIRQWakePending`. Production clears that bit
only after the final `unmaskRuntimeWorkerIRQ()` succeeds, or when
`stopRuntimeWorkerIRQ()` disarms the source. This is required because the bit
represents the outstanding deferred MSI obligation, not merely whether the
hardware is currently masked.

The R07-D host method mock incorrectly cleared `_runtimeIRQWakePending` as soon
as worker masking succeeded. That made its lifecycle model weaker than
production and failed to test the intended timer-continuation behavior. The mock
now matches production. Tests cover:

- Deferred filter admission followed by successful worker mask and service.
- Pending RX work keeping `_runtimeIRQWakePending` latched while the device stays
  masked and a timer continuation is scheduled.
- Repeated MSI filter callback coalescing during that continuation, with no
  additional BAR transaction.
- Final continuation clearing the bit only after successful device unmask and
  readback.
- Stop while a deferred MSI is pending, clearing the obligation and preventing
  a subsequent queued action from accessing BARs or servicing queues.

## Lifecycle / serialization audit

The production call graph provides the following synchronization boundaries:

1. `controlWMIRuntime()` is invoked through `_wmiWorkLoop->runAction()` for
   start/stop control. Its `endWMIRuntime()` path disarms the IRQ source while
   executing on the work-loop gate.
2. `controlPMTeardown()` is also invoked through `runAction()` and calls
   `endWMIRuntime()` / `quarantineRuntimeWithoutMMIO()` under that gate.
3. `releaseWMIRuntime()` first requests the stopped action through `runAction()`,
   then disarms again, removes the IRQ event source, and only afterwards frees
   `_runtimeIRQLock`, clears the MMIO hook, and frees `_runtimeWakeLock`.
4. The vendored `IOWorkLoop.h` documents `removeEventSource()` as synchronous:
   it does not return until the work loop acknowledges removal. This supports
   the event-source teardown boundary; it does not independently prove every
   provider interrupt-controller detail on macOS 15.8.3.

`stopRuntimeWorkerIRQ()` itself is a disarm/disable operation, not a standalone
work-loop drain primitive. Its safety depends on the above call-site
serialization and the later synchronous event-source removal before lock/hook
resources are freed. Do not move calls to arbitrary threads without adding an
explicit work-loop synchronization step.

## Comment correction

The filter's `InterruptScope` comment now distinguishes the MSI no-wait
try-lock/already-awake path from the still-bounded INTx wake path. This is a
comment-only production change.

## Validation

- `python3 -m pytest -q tests`: **169 passed, 26 subtests passed**.
- `python3 -m unittest discover -s tests -p 'test_*.py'`: **169 passed**.
- `tests/test_runtime_irq.cpp`: compiled with C++17, `-Wall -Wextra -Werror`,
  ASan and UBSan; passed with the new continuation and stop-while-pending cases.
- No macOS Kext build, Kext load, or physical MSI/INTx test was performed in
  this environment. Host mocks do not establish actual controller replay or
  pending semantics.

## Next required hardware evidence

On the target macOS 15.8.3 machine, verify MSI delivery while the target is
runtime-asleep and while `_runtimeWakeLock` is contended; verify that deferred
worker masking precedes CE ACK; exercise repeated arrivals during timer
continuation and rearm; and confirm stop/PM transitions do not leave a live
provider callback. Keep INTx on its separate shared-line path until its cause
read behavior is independently validated.
