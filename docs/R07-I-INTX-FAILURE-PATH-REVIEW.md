# R07-I — INTx failure-path and lock-order review

## Scope

This is a source-level review of the R07-H tree. It does not change production
interrupt behavior. Host tests can verify the selected branches and call order,
but cannot establish IOFilterInterruptEventSource replay behavior, physical
INTx deassertion, or PCIe timing on the target Mac.

## Confirmed cause-read failure path

`runtimeIRQFilter()` executes while holding `_runtimeIRQLock`. For INTx
(`!_irqMessaged`), it reads `PCIE_INTR_CAUSE` through `Ath10kRegisterIO`.
A failed read or `0xffffffff` currently:

1. increments the corresponding diagnostic counter;
2. sets `_runtimeIRQMaskFailed = true`;
3. returns `true`, causing the filtered interrupt action to be scheduled;
4. `runtimeIRQAction()` calls `maskRuntimeWorkerIRQ()`;
5. that helper refuses another mask attempt while `_runtimeIRQMaskFailed` is set;
6. the action calls `endWMIRuntime("runtime-irq-mask")`.

This deliberately avoids servicing CE without reliable interrupt state, but it
collapses several distinct causes (runtime-target wake timeout, denied access,
MMIO fault, all-ones read) into a terminal WMI runtime teardown. It may therefore
turn a transient/ambiguous shared-line observation into a driver restart. The
counter values improve diagnosis but do not change this behavior.

Do not change the filter to `return false` on read failure without a proven
platform-specific shared-INTx strategy. The line may remain asserted, and the
filter/action contract does not by itself prove that dropping this event is
safe. Conversely, returning `true` can schedule work for an interrupt not
proven to belong to this device. This remains an explicit unresolved tradeoff.

## Mask transaction failure

`maskRuntimeWorkerIRQLockedResult()` performs a sequence:

1. write `PCIE_INTR_ENABLE = 0`;
2. clear firmware and CE causes;
3. read `CORE_CTRL`;
4. clear the PCIe register-31 enable bit;
5. read back `PCIE_INTR_ENABLE` and require zero.

Each step returns immediately on a non-`Granted` result. A failure after step 1
can leave the device partially masked/cleared. The caller marks
`_runtimeIRQMaskFailed`, and the worker enters `endWMIRuntime`. There is no
rollback attempt, which is appropriate for a fail-closed path: attempting to
re-enable after an ambiguous transaction could re-expose an unserviced IRQ.
The later teardown/quarantine path must remain responsible for proving DMA
quiescence before releasing mappings.

## Lock-order review

The observed nested acquisition in the IRQ filter/worker path is
`_runtimeIRQLock -> RegisterIO access hook -> _runtimeWakeLock`. The reviewed
runtime power helpers acquire `_runtimeWakeLock` but do not acquire
`_runtimeIRQLock` while holding it. No reverse nested order was found in the
reviewed source. This is a source audit, not a proof against callbacks outside
this tree or undocumented IOKit reentrancy.

MSI remains distinct: its MMIO access hook uses try-lock and returns `Deferred`
when the wake lock is unavailable or the target is asleep. INTx still uses the
bounded wake path and can report a `Fault` after its interrupt-context budget.
Do not generalize MSI's deferred semantics to INTx until shared-line ownership
and event-source scheduling behavior are established.

## Required next design step

Before changing production policy, introduce an explicit INTx cause observation
result that distinguishes at least `Granted`, `Deferred/temporarily unavailable`,
`Denied/PM blocked`, `Fault`, and `AllOnes`. Then design and test the full
filter/action state transition for each result, including whether the source is
masked, whether the filter claims the event, how the shared line is deasserted,
and how the action is safely replayed. Do not implement that state machine by
reusing `_runtimeIRQWakePending` until INTx-specific semantics are demonstrated.

## Validation boundary

Static wiring tests assert the current failure-to-teardown path and mask
transaction order. They do not prove hardware behavior. No production code was
changed, and no macOS Kext build/load or physical INTx test was performed.
