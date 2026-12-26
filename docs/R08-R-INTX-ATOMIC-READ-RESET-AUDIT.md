# R08-R — INTx counter atomic access and reset audit (2026-12-24)

## Scope

Source audit only. No IRQ filter, counter storage, power, or runtime behavior is
changed in this increment. The audit distinguishes the eight INTx-specific
counters from the broader `_irqObservedCount` diagnostic.

## Findings

1. The eight INTx-specific fields are `volatile UInt32` members on
   `Ath10kPCIDevice`. Their observed mutation sites are in
   `Ath10kPCIDevice::runtimeIRQFilter()` and use `OSIncrementAtomic()` through
   a `reinterpret_cast<volatile SInt32 *>`. The filter holds
   `_runtimeIRQLock` while classifying and incrementing these counters.
2. No explicit assignment/reset of those eight INTx-specific fields was found
   in the current source tree. They are initialized to zero at object
   construction and otherwise incremented. Their 32-bit representation can
   wrap; the code does not publish a wrap count or wider accumulator.
3. `publishWMIRuntimeProperties()` reads the fields through ordinary
   `volatile UInt32` lvalue conversions, then publishes each property
   independently with `setProperty(..., 32)`. `volatile` does not itself make
   a load an OSAtomic operation or create synchronization with
   `OSIncrementAtomic`. The publisher does not acquire `_runtimeIRQLock`.
   Therefore the source does not establish a synchronized counter snapshot
   contract. On the supported x86_64 target a naturally aligned 32-bit load is
   expected to be indivisible at the hardware level, but that is not a
   substitute for a documented atomic-load/memory-order contract and does not
   make the eight properties a coherent aggregate.
4. `publishWMIRuntimeProperties()` is called from runtime IRQ startup,
   WMI/runtime maintenance, diagnostic publication, and the power-state work
   path. Several of these are serialized through the WMI work-loop gate, but
   the interrupt filter runs independently and may increment while properties
   are being read/published. Individual `setProperty` calls are also separate
   registry updates.
5. `_irqObservedCount` is a separate aggregate counter. It is incremented by
   both `interruptHandler()` and `runtimeIRQFilter()` and is explicitly reset
   to zero in `prepareIRQParity()`. That reset occurs during IRQ preparation,
   before the later IRQ registration flow in that method. It must not be
   conflated with the eight INTx-specific counters or described as a strictly
   lifetime-monotonic count across repeated IRQ preparation.
6. The atomic API boundary currently treats storage declared `UInt32` as
   `SInt32` via `reinterpret_cast`. The bit width matches, but the source does
   not document the intended signed-overflow/wrap contract or provide a
   compile-time wrapper that centralizes this representation assumption.
   This is a verification item, not a claim that the current x86_64 atomic
   instruction is known to fail.

## Contract decision

- Keep all eight INTx-specific values as best-effort per-object 32-bit
  observations. Do not claim that a batch of IORegistry properties is an
  atomic snapshot.
- Keep `_irqObservedCount` semantically separate: it is reset by IRQ
  preparation and aggregates more than the INTx-only filter path.
- Do not add a lock acquisition to the interrupt filter or publisher as an
  audit-only change. Any future synchronization design must account for
  interrupt context, lock ordering, and bounded execution.
- Before changing the producer, verify the supported SDK's `OSIncrementAtomic`
  contract, the matching atomic-load primitive (or a safe snapshot mechanism),
  and wrap behavior on the target x86_64 macOS release.
- If a coherent multi-counter snapshot is required, define what coherence
  means: an odd/even publication sequence can detect concurrent publication,
  but cannot make independently incremented counters represent one hardware
  instant unless the increments themselves participate in a compatible
  synchronization protocol.

## Required validation before a producer change

1. Confirm exact `OSAtomic` declarations and semantics in the target SDK.
2. Test concurrent INTx filter increments while the work-loop publisher runs.
3. Verify 32-bit wrap and conversion/zero-extension through `setProperty` and
   actual `ioreg` output.
4. Exercise IRQ prepare/register/stop/reprepare and confirm the intended reset
   boundary for `_irqObservedCount`.
5. Confirm no new lock can deadlock or extend interrupt latency, and measure
   filter execution bounds on target hardware.
6. Only then decide whether to add a dedicated atomic snapshot/load helper,
   wider counters, or sequence metadata. Keep object generation, counter
   reset epoch, and snapshot consistency as independent fields/contracts.

## Validation boundary

This is a source-level audit against the rolling source package. It does not
claim a macOS Kext build, Kext load, runtime concurrency test, or physical
hardware validation.
