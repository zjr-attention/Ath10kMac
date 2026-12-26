# R08-Q — INTx counter lifetime and publisher contract audit (2026-12-24)

## Scope

Source audit only. This increment records the actual producer-side contract and
its limits; it does not add diagnostic properties, alter counter storage, or
change IRQ/runtime behavior.

## Producer findings

1. The eight INTx diagnostic counters are `volatile UInt32` members of
   `Ath10kPCIDevice`, initialized to zero in the class definition
   (`src/kext/Ath10kPCIDevice.hpp`).
2. Their only observed runtime mutations in the current source are
   `OSIncrementAtomic` calls in `Ath10kPCIDevice::runtimeIRQFilter`
   (`src/runtime/Ath10kRuntime.cpp`). The audit found no explicit reset or
   assignment to these counters in the Kext source. This is a source-tree
   observation, not a guarantee about future changes or an externally
   specified lifecycle contract.
3. `publishWMIRuntimeProperties()` reads each counter and publishes it as a
   32-bit IORegistry property. It is called from the WMI runtime maintenance
   path and from `publishDiagnosticProperties()`. The properties are written
   one at a time; there is no begin/end sequence, lock-protected aggregate, or
   atomic multi-property snapshot protocol.
4. Consequently, a collector can observe values from different publication
   moments. The current producer does not publish a trustworthy object
   generation, counter epoch, or snapshot sequence to qualify cross-sample
   deltas. `Ath10kPMDriverGeneration` remains the provider IORegistry entry ID
   and is not a substitute.
5. `stop()` drains runtime work and tears down resources; `free()` repeats
   teardown defensively. The counter fields are not explicitly reset in these
   functions. Their in-class zero initialization is associated with object
   construction, but this audit does not claim that IOService lifecycle
   callbacks prove a globally unique object identity or non-reuse guarantee.

## Contract decision

- Treat the published counter properties as best-effort diagnostic snapshots,
  not a transactional set.
- Do not infer same-object continuity from provider identity, equal counter
  values, or a matching synthetic counter epoch.
- Do not publish or consume `Ath10kDiagnosticGeneration`,
  `Ath10kDiagnosticCounterEpoch`, or snapshot-sequence properties until their
  allocation, reset, ordering, and publication semantics are implemented and
  verified in production code.
- Until then, the R08-P analyzer behavior remains correct: cross-sample
  counter deltas are withheld when a verified driver-object generation is
  absent. Per-sample values may still be reported as observations, with
  explicit uncertainty.

## Follow-up requirements before any producer implementation

1. Choose an object identity mechanism with documented uniqueness and
   non-reuse scope (at minimum across a capture session); do not reuse
   `getRegistryEntryID()`.
2. Define whether counters persist across runtime stop/restart on the same
   object and whether any reset is possible. If a reset is introduced, advance
   a counter epoch before or atomically with resetting every covered counter.
3. Define publication consistency separately from object identity and counter
   reset identity. An odd/even sequence can bracket a property batch but does
   not make the independent counter atomics one coherent hardware instant.
4. Specify 32-bit wrap handling and verify the atomic load/publication pattern
   on supported macOS architectures.
5. Add producer-side tests for object recreation, stop/restart, reset ordering,
   concurrent increments during publication, and sequence retry behavior.
6. Validate the actual `ioreg` representation on the target macOS release
   before changing the collector's parser contract.

## Regression guard

A host-side analyzer test now injects a stable `Ath10kPMDriverGeneration`
provider ID into both records while removing `Ath10kDiagnosticGeneration`.
The analyzer must still report `driver_identity_unknown` and withhold the
cross-sample total. This prevents future code from accidentally promoting the
provider IORegistry entry ID into a driver-object generation.

## Validation boundary

This is a documentation-only audit based on source inspection. No Kext source
was changed, and no macOS build, Kext load, IOKit runtime test, target `ioreg`
capture, or physical hardware test is claimed.
