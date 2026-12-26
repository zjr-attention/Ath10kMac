# R08-U — INTx counter access matrix and strategy decision

Date: 2026-12-24

## Scope and evidence boundary

This is a source-only audit of the R08-T rolling source package, combined with
review of the target-Mac R08-T probe artifacts uploaded on 2026-12-24. No
production Kext C++ is changed.

The uploaded probe archive contains `environment.txt`, both source files, and
both `clang -H` traces, but no `RESULT.txt`. The script uses `set -e` and runs
the OSAtomic translation unit before the C11 translation unit. Because the
OSAtomic trace was produced and the script proceeded to produce the C11 trace,
the OSAtomic compile step completed successfully. The C11 compile step then
failed because the vendored `machine/smp.h` includes a missing `i386/smp.h`.
The reported exit status 1 is therefore attributable to the C11 compile step
in this run. This proves compile-time acceptance of the OSAtomic declarations
under the captured target flags; it does not prove runtime semantics.

Target environment in the uploaded artifact: macOS 15.8.5 x86_64, Xcode 26.3
(17C529), Apple clang 17.0.0, MacOSX26.2 SDK. This supersedes earlier
15.8.3 environment notes for this probe run.

## Counter inventory and access matrix

The eight INTx-specific fields are declared as `volatile UInt32`, initialized
to zero by in-class member initializers, and are members of one
`Ath10kPCIDevice` object. Their names, sole writer, and published property are:

| Field | Writer / condition | Atomic API | Publisher property | Explicit reset found |
|---|---|---|---|---|
| `_runtimeIRQIntxCauseReadFailureCount` | `runtimeIRQFilter()`, cause read result not `Granted` | `OSIncrementAtomic` | `Ath10kINTxCauseReadFailureCount` | No |
| `_runtimeIRQIntxCauseDeferredCount` | `runtimeIRQFilter()`, cause result `Deferred` | `OSIncrementAtomic` | `Ath10kINTxCauseDeferredCount` | No |
| `_runtimeIRQIntxCauseDeniedCount` | `runtimeIRQFilter()`, cause result `Denied` | `OSIncrementAtomic` | `Ath10kINTxCauseDeniedCount` | No |
| `_runtimeIRQIntxCauseFaultCount` | `runtimeIRQFilter()`, cause result `Fault` or default | `OSIncrementAtomic` | `Ath10kINTxCauseFaultCount` | No |
| `_runtimeIRQIntxCauseAllOnesCount` | `runtimeIRQFilter()`, cause equals `0xffffffffu` | `OSIncrementAtomic` | `Ath10kINTxCauseAllOnesCount` | No |
| `_runtimeIRQIntxNotOursCount` | `runtimeIRQFilter()`, no owned cause bits | `OSIncrementAtomic` | `Ath10kINTxNotOursCount` | No |
| `_runtimeIRQIntxOwnedCount` | `runtimeIRQFilter()`, owned cause bits | `OSIncrementAtomic` | `Ath10kINTxOwnedCount` | No |
| `_runtimeIRQIntxMaskFailureCount` | `runtimeIRQFilter()`, mask operation failure for INTx | `OSIncrementAtomic` | `Ath10kINTxMaskFailureCount` | No |

All eight increments are in the `runtimeIRQFilter()` implementation in
`src/runtime/Ath10kRuntime.cpp`. The filter acquires `_runtimeIRQLock` with
interrupts disabled before the counter decision paths and releases it on each
return path. Thus filter invocations are serialized with respect to these
writes by the existing lock. The increments nevertheless use
`OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&field))`.

No other production-source writer, ordinary reader, or explicit reset of
these eight fields was found. The in-class initializer gives each new C++
object an initial zero value; absence of reset assignments in the inspected
source is not a promise that the object survives or is recreated in any
particular provider lifecycle. The counters are 32-bit and no wider
accumulator or wrap counter exists.

### Publisher access

`Ath10kPCIDevice::publishWMIRuntimeProperties()` reads each field by ordinary
`volatile UInt32` lvalue conversion and calls `setProperty(name, value, 32)`
separately. It does not acquire `_runtimeIRQLock`. The eight reads and eight
registry updates are therefore not one atomic batch. A filter invocation can
run on another CPU and update a counter while the publisher is collecting or
publishing the values. The existing lock serializes filter writers, but does
not serialize the publisher.

Source call sites found:

- `src/runtime/Ath10kRuntime.cpp`: after runtime IRQ enable/unmask completes.
- `src/kext/Ath10kPCIDevice.cpp`: WMI maintenance path when `maintenance` is
  true; also from `publishDiagnosticProperties()`.
- `src/runtime/Ath10kPower.cpp`: power-event handling after power-state
  publication.

These call sites execute in startup, WMI maintenance/diagnostic, and power
work paths. Some are work-loop/gate serialized with each other, but none of
that makes them mutually exclusive with the interrupt filter. The current
property contract is best-effort per-counter diagnostics, not a coherent
multi-property snapshot.

## Separate aggregate: `_irqObservedCount`

`_irqObservedCount` is not one of the eight INTx-specific counters. It is also
`volatile UInt32`, but has two production increment sites:

1. `interruptHandler()` in `src/kext/Ath10kPCIDevice.cpp`.
2. `runtimeIRQFilter()` in `src/runtime/Ath10kRuntime.cpp`.

It is explicitly reset in `prepareIRQParity()` before the later IRQ
registration flow. Its increments can originate from distinct interrupt
paths, so it must not inherit assumptions made about the eight fields' single
filter writer. The reset is a counter discontinuity / epoch boundary, not
proof of a new `Ath10kPCIDevice` object. Driver object generation, counter
reset epoch, and property snapshot consistency remain independent concepts.

## Strategy decision matrix

| Candidate | What it could provide | Blocking issues / cost | R08-U disposition |
|---|---|---|---|
| Keep ordinary volatile publisher reads | Minimal change; best-effort diagnostics | No explicit atomic-load contract against OSAtomic RMW; no coherent batch | Acceptable only while properties are explicitly documented as approximate diagnostics; not approved as a strict counter-read contract |
| `OSAddAtomic(0, ...)` for each read | Same legacy OSAtomic family as increments; potential per-counter atomic RMW read | Zero-add-as-load is not separately documented; RMW cost/contended cache-line traffic; same `UInt32` storage / `SInt32 *` representation issue; no memory barrier guarantee | Candidate only; not approved for production |
| Change storage to `volatile SInt32` | Removes the immediate signed-pointer cast mismatch | Does not define signed overflow behavior; consumers currently treat values as unsigned 32-bit diagnostics; wrap and zero-extension contract must be specified | Not approved without a complete type/wrap review |
| Change to C11 `atomic_uint` / `os_atomic_load` | Standardized atomic object and explicit load order if all accesses use a compatible model | Current fields are not C11 atomic objects; mixed C11 load and OSAtomic increments are not established as interoperable; target probe is blocked by missing `i386/smp.h` dependency | Blocked; do not cast current fields or mix APIs |
| Copy all eight under `_runtimeIRQLock`, publish after unlock | Could create one logical counter sample if every writer continues to hold that lock; keeps `setProperty` outside the lock | Adds lock acquisition to publisher paths; must audit all call contexts, lock ordering, interrupt-disabled spin duration, and teardown; properties still become visible one by one unless a sequence/snapshot property is added | Most plausible coherent-sample candidate, but requires a focused lock-context audit and target runtime validation before code change |
| Add sequence counter around publisher only | Could identify publication generations to readers | Cannot make independently updated counters one instant unless writers participate in the protocol; publication sequence alone does not synchronize counter updates | Insufficient by itself |
| Per-CPU counters | Reduces shared cache-line contention | Requires CPU identity, aggregation, migration/interrupt semantics, reset and teardown design; changes diagnostic semantics | Out of scope / not justified |

## Contract decision for this increment

1. Keep the eight fields as per-object 32-bit diagnostic counters for now.
2. Treat each published property as a best-effort value; do not claim an
   atomic eight-counter snapshot.
3. Do not change field types, introduce C11 atomics, add `OSAddAtomic(0)`
   reads, or add locks in this increment.
4. Preserve the existing distinction between the eight INTx-only fields and
   `_irqObservedCount`.
5. Preserve separate metadata contracts for driver object generation,
   counter reset epoch, and snapshot consistency.
6. Treat OSAtomic compile acceptance as one resolved compile-time gate only;
   it does not settle signed/unsigned object representation, wrap behavior,
   atomic-read semantics, memory ordering, or actual runtime concurrency.

## Required evidence before a production access change

- Decide whether consumers require approximate independent values, atomic
  per-counter values, or one coherent group snapshot. Do not pay for stronger
  synchronization without a defined consumer requirement.
- If considering `OSAddAtomic(0)`, test the exact target implementation with
  concurrent increments, including near-wrap values, and inspect the emitted
  code / measured interrupt-path impact. Document the storage representation.
- If considering C11 atomics, repair or correctly source the missing SDK
  dependency headers, compile the target probe, and design a single compatible
  atomic access model for both writers and readers; a pointer cast is not a
  conversion to a C11 atomic object.
- If considering a lock-protected copy, enumerate every publisher call
  context and nested lock, verify no caller already holds `_runtimeIRQLock`,
  assess cross-CPU spin and interrupt-disabled latency, and keep registry
  updates outside the lock. Add runtime stress coverage before adoption.
- Test 32-bit wrap, `setProperty(..., 32)` conversion, `ioreg` output,
  prepare/register/stop/reprepare behavior, and object teardown/recreation.
- Keep any counter epoch and snapshot sequence explicit and distinct from
  `Ath10kDiagnosticGeneration` / driver object generation.

## Validation boundary

This increment is source inspection and host-side regression coverage only.
It does not claim a macOS Kext build/link, Kext load, runtime concurrency
stress, `ioreg` validation, interrupt-latency measurement, or physical
hardware test. No production Kext C++ changes are included.
