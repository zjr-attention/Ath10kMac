# R08-W — INTx publisher lock contention and freshness review

Date: 2026-12-24

## Scope

This is a source/SDK-contract review of the R08-V snapshot implementation. It
makes no production C++ changes. The question is whether taking
`_runtimeIRQLock` from a WMI/work-loop publisher is an acceptable way to obtain
an eight-counter source snapshot when the same lock also protects the runtime
interrupt filter and MMIO sequences.

## Confirmed lock contract

The vendored `MacKernelSDK/Headers/IOKit/IOLocks.h` documents:

- `IOSimpleLockLock()` spins until acquisition and disables preemption.
- `IOSimpleLockTryLock()` returns immediately: true means acquired; false means
  the lock was already held.
- `IOSimpleLockLockDisableInterrupt()` first disables local interrupts and
  then calls the spinning lock operation.
- `IOSimpleLockUnlockEnableInterrupt()` unlocks and restores the prior local
  interrupt state.

The production filter holds `_runtimeIRQLock` across more than the eight
counter increments. Its path can enter the register access hook, acquire
`_runtimeWakeLock`, and perform register transactions including posted-write
readback. Therefore the publisher's R08-V acquisition can wait behind a
critical section whose duration includes MMIO and whose upper bound has not
been measured on target hardware. During that wait, the publisher CPU has
local interrupts disabled and is spinning.

## What R08-V improves and what it costs

- Improves source-side coherence: the eight values are copied while all
  filter writers are excluded by the same lock.
- Keeps IORegistry `setProperty()` outside the IRQ lock, avoiding registry work
  inside the interrupt critical section.
- Introduces a contended publisher-side spin/wait path that may disable local
  interrupts while the filter is performing MMIO on another CPU.
- Does not make the eight IORegistry property writes atomic as a group.
- Has no measured target-Mac worst-case wait, interrupt-off duration, or
  throughput impact yet.

## Candidate alternatives

### 1. Non-blocking try-lock snapshot

The SDK provides `IOSimpleLockTryLock()`. A thread-context publisher could
first save/disable local interrupt state with `ml_set_interrupts_enabled(false)`,
then attempt the try-lock. On failure it must restore the exact prior interrupt
state and avoid blocking. On success it can copy the eight counters, unlock,
and restore the prior state.

This avoids waiting behind the filter's MMIO section. It does not by itself
solve the diagnostic freshness contract: a failed attempt must not silently
publish a partial or mixed set. A future implementation needs an explicit
policy such as retaining the last complete snapshot and exposing whether the
current refresh succeeded, or skipping the entire counter refresh. Any validity
or sequence property must be designed so readers can detect an in-progress or
stale publication; a lone boolean is not automatically an atomic multi-property
protocol.

### 2. Dedicated counter lock

A separate lock around counter increments and snapshot copies could make the
critical section short, but it adds nested locking to the interrupt filter.
The lock order, interrupt disabling, filter execution cost, and interaction
with `_runtimeIRQLock` must be explicitly designed. It is not automatically
safer merely because the copied fields are diagnostic counters.

### 3. Atomic reads / C11 atomics

The OSAtomic/C11 evidence from R08-S/R08-T remains incomplete for production
selection. The target probe compiled the OSAtomic translation unit but the
C11 translation unit failed due to the missing vendored `i386/smp.h` dependency.
Compile acceptance does not establish wrap behavior, zero-add read semantics,
mixed-family interoperability, or a valid C11 object model for existing
`volatile UInt32` storage.

### 4. Per-CPU counters or sequence protocol

These could reduce contention or provide a reader consistency protocol, but
require new lifecycle, aggregation, wrap, and publication contracts. No
implementation is justified by current source evidence alone.

## Decision

Do not treat the R08-V blocking snapshot as latency-validated. Do not replace it
speculatively in this increment. The immediate gate is to build and symbol-check
R08-V on the target Mac, then measure lock contention and interrupt-off time
under sustained INTx/MSI activity with periodic diagnostic publication enabled.

If the measurement shows material contention, the preferred next experiment
is a fail-closed non-blocking try-lock refresh with an explicit freshness state,
not another blocking lock or an unverified atomic-load cast. That experiment
must retain the previous complete counter snapshot on contention and make
staleness visible without claiming that independent IORegistry properties form
an atomic transaction.

## Validation boundary

This document is based on source inspection and the vendored SDK header
contract. It does not measure real scheduler behavior, interrupt latency,
filter lock hold time, IORegistry reader races, or QCA hardware behavior. No
production C++ changed in R08-W; no new target build is required for this
review itself. R08-V's production C++ build gate remains outstanding.
