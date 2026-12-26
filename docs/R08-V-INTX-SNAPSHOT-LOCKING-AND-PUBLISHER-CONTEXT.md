# R08-V — INTx snapshot locking and publisher-context audit

Date: 2026-12-24

## Scope

This increment follows R08-U. It makes the eight INTx diagnostic counters a
single source-side snapshot when the runtime IRQ lock exists, while keeping
all IORegistry `setProperty()` calls outside that lock. It does not change the
interrupt filter, counter storage type, increment primitive, reset policy,
interrupt ownership, or hardware datapath.

## Publisher call-context inventory

The production call sites were traced through their callers:

| Call path | Execution context | IRQ lock lifecycle |
|---|---|---|
| `runDeferredProbe()` → `publishDiagnosticProperties()` | deferred startup thread | Before runtime IRQ lock allocation/arming; no filter writer exists |
| `controlWMIRuntime()` → `startRuntimeWorkerIRQ()` → `publishWMIRuntimeProperties()` | WMI work-loop gate | IRQ lock allocated before event-source registration/arming |
| `serviceRuntime()` maintenance → `publishWMIRuntimeProperties()` | WMI work-loop event-source/timer path | IRQ lock remains alive while runtime IRQ source is active |
| `controlWMIRuntime()` → `endWMIRuntime()` → `publishDiagnosticProperties()` | WMI work-loop gate | IRQ source is disarmed; source and lock remain alive until release |
| `controlPowerState()` → `publishWMIRuntimeProperties()` | WMI work-loop gate via `runAction()` | IRQ lock lifecycle is serialized by the same work-loop teardown path |

`releaseWMIRuntime()` first dispatches runtime stop through the WMI work loop,
then removes/releases the IRQ event source, and only then frees
`_runtimeIRQLock`. No publisher call site was found after that lock-free step.

The early deferred-startup publication is the only known call path where the
lock is absent. At that point the IRQ lock has not yet been allocated and the
runtime event source cannot have been armed, so the filter cannot be a writer.
The no-lock branch is intentionally restricted to this pre-IRQ lifecycle
window; it is not a general fallback for an active runtime.

## Lock and MMIO ordering

`runtimeIRQFilter()` takes `_runtimeIRQLock` before incrementing any of the
eight counters. In the same critical section it may access device registers;
the register access hook can then acquire `_runtimeWakeLock` (or try-lock it
for MSI). The observed nested order is therefore:

`_runtimeIRQLock` → `_runtimeWakeLock` → MMIO transaction.

The publisher takes only `_runtimeIRQLock`, copies eight 32-bit values, and
releases it before calling `setProperty()`. It does not acquire
`_runtimeWakeLock`, call MMIO, enter the work loop, or invoke another IRQ
operation while holding the IRQ lock. The audited source did not reveal a
reverse `_runtimeWakeLock` → `_runtimeIRQLock` nested acquisition.

The IRQ lock's critical section is not a trivial counter-only section: filter
paths can perform several register operations, including posted-write
readback. A publisher waiting for that lock has local interrupts disabled by
the `IOSimpleLockLockDisableInterrupt()` contract. This is a correctness-first
snapshot, but its worst-case wait/interrupt latency has not been measured on
the target Mac. It must be measured under interrupt load before treating the
latency impact as validated.

## Implemented snapshot contract

`publishWMIRuntimeProperties()` now:

1. Initializes eight local `UInt32` snapshot values.
2. If `_runtimeIRQLock` exists, takes it once and copies all eight counters.
3. Releases the lock before the first IORegistry property update.
4. If the lock is absent, reads the counters in the pre-IRQ startup window,
   before the filter can run.
5. Publishes the eight copied values using the existing property names and
   32-bit property widths.

Because all eight writers are serialized by the same lock, the local values
represent one source-side instant (modulo the counters' 32-bit wrap domain).
The eight IORegistry properties are still written separately. A reader of the
registry can observe a mixture of old and new properties if it races the
publication sequence; this change does **not** create an atomic registry
transaction or a publication sequence number.

The existing `OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>)` writer
operations and `volatile UInt32` field declarations remain unchanged. This
increment does not settle the signed-pointer/unsigned-storage language
contract or wrap semantics. It also does not change `_irqObservedCount`, whose
writer and reset lifecycle is separate.

## Regression coverage

`tests/test_r08u_intx_counter_contract.py` now asserts that:

- each counter is copied in the lock-protected snapshot branch;
- the lock is released before the first INTx `setProperty()` call;
- the pre-arm no-lock fallback remains explicit;
- all eight existing IORegistry property names remain present;
- each counter still has only its existing interrupt-filter increment site.

These are source-contract tests. They do not simulate IOKit lock scheduling,
interrupt delivery, register access latency, or concurrent IORegistry readers.

## Validation boundary and next gate

Host tests and static checks can validate the source structure. They cannot
validate target-kernel lock behavior or latency. Because this increment changes
production Kext C++ in `src/kext/Ath10kPCIDevice.cpp`, the target Mac must run:

```sh
make kext
python3 scripts/check-kext-symbols.py \
  "build/out/Ath10kMac.kext/Contents/MacOS/Ath10kMac"
```

After successful build and symbol check, runtime validation should compare
interrupt/worker responsiveness with periodic diagnostics enabled and disabled,
under both INTx and MSI where available. Do not infer hardware correctness from
a successful compile or symbol check.

No target Mac Kext build, load, runtime latency measurement, or hardware test
was performed in this environment.
