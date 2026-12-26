# R08-S — OSAtomic SDK contract audit

Date: 2026-12-24

## Scope

This increment inspects the SDK headers vendored by this repository and the
current INTx counter access sites. It does not modify production Kext C++ and
does not claim that the vendored declarations are identical to every header
set installed by the target Mac's Xcode environment.

## SDK provenance observed in the repository

`MacKernelSDK/README.md` identifies the base as the macOS 11 SDK from Xcode
12.0 (12A7209), with additional headers from `xnu-8019.80.24`. The project
README states that MacKernelSDK is vendored directly and the Makefile points
header search paths at this tree. This establishes which local header text is
available for source review; it does not establish the exact SDK/header search
resolution used by a particular target-Mac build.

## `OSIncrementAtomic`

`MacKernelSDK/Headers/libkern/OSAtomic.h` declares:

```c
extern SInt32 OSIncrementAtomic(volatile SInt32 * address);
```

The header documentation states that it increments the 32-bit value by one,
returns the value before increment, and requires a 4-byte-aligned address.
It describes atomicity with respect to coherent main system memory and warns
against using it for noncacheable device memory.

The declaration and documentation do not specify a signed-overflow policy,
wrap counter, saturation behavior, or a C/C++ language-level contract for
accessing an object declared as `UInt32` through a `SInt32 *`. The existing
`reinterpret_cast` is therefore a known type-contract question, not proof of
a runtime failure. Do not claim signed overflow is defined modulo 2^32 based
on this header alone.

## Candidate read mechanisms

### `OSAddAtomic(0, address)`

The same header declares `OSAddAtomic(SInt32, volatile SInt32 *)`, documents
that it atomically adds the amount, and returns the value before the addition.
A zero amount is therefore a plausible atomic read-modify-write candidate for
a 32-bit counter, using the same OSAtomic family as the current increment.
However:

- the header does not separately document a zero-add-as-load idiom;
- it is still an atomic read-modify-write operation, not a plain load;
- the declaration retains the `SInt32` pointer/type issue;
- the header explicitly says current `OSAddAtomic` versions contain no memory
  barriers (the documentation notes older incarnations did);
- no target SDK build or runtime test has verified this use in this project.

Treat it as a candidate for a small target-SDK compile/runtime experiment, not
as an approved production change.

### `os_atomic_load`

`MacKernelSDK/Headers/machine/atomic.h` provides `os_atomic_load(p, m)`,
a wrapper around C11 `atomic_load_explicit`. It accepts an atomic variable
pointer and an explicit ordering such as `relaxed`, `acquire`, or `seq_cst`.
The current counters are declared as `volatile UInt32`, and their increments
use legacy `OSIncrementAtomic`; simply casting these fields to an atomic
pointer does not establish a valid C11 atomic-object lifetime/type contract or
prove interoperability between the two access families. Do not introduce
`os_atomic_load` by cast alone.

The vendored `OSAtomic.h` itself does not expose a dedicated ordinary atomic
load function. The existence of `os_atomic_load` in a separate header does not
make the current mixed access pattern valid automatically.

## Current source implications

- Eight INTx counters remain `volatile UInt32` per-device fields.
- Increment operations are performed through `OSIncrementAtomic` with a
  `volatile SInt32 *` reinterpret cast.
- `publishWMIRuntimeProperties()` currently uses ordinary volatile loads and
  independently publishes each counter.
- No source change is made in this increment. No lock is added to the interrupt
  filter or publisher.

## Required verification before changing production access

1. On the target iMac, record the actual compiler include trace or preprocessor
   include path proving which `OSAtomic.h` and `machine/atomic.h` are selected.
2. Compile a minimal Kext-compatible translation unit against that exact
   target build configuration for each proposed primitive; do not rely only on
   Linux host compilation.
3. Confirm whether the target SDK's `OSAddAtomic(0, ...)` declaration and
   implementation are available for the deployment target and test that
   concurrent increments are not lost when paired with zero-add reads.
4. Resolve the storage-type contract explicitly: either document a supported
   unsigned-counter representation/access strategy or change the field type
   only after reviewing all readers, reset behavior, wrap semantics, and ABI /
     IORegistry conversion.
5. Define whether reads need only per-counter atomicity or a coherent
   multi-counter snapshot. A sequence counter around independent loads does
   not make all counters represent one hardware instant unless the writer and
   reader protocol actually brackets and retries all relevant updates.
6. Evaluate interrupt-context latency, lock ordering, and teardown/reset
   boundaries before any synchronization change.
7. Run the focused target-Mac build and symbol check, then concurrency tests;
   Kext load and physical hardware validation remain separate gates.

## Validation boundary

This is a source/header audit only. It does not establish the target Mac's
resolved SDK headers, compile/link success, Kext loadability, runtime memory
ordering, counter wrap behavior, interrupt latency, or physical QCA hardware
behavior. No production Kext C++ changed; no target-Mac build is requested for
this documentation-only increment.
