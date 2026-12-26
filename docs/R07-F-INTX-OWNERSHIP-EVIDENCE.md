# R07-F — Shared INTx ownership evidence (host-only)

## Scope and production boundary

This increment adds an evidence-classification test only. It does not change
`runtimeIRQFilter()`, `runtimeIRQAction()`, PCI interrupt registration, MSI
handling, device masking, CE acknowledgement, or PM teardown.

The production shared-INTx path currently reads QCA `PCIeIntrCause` in the
filter and checks the firmware/CE cause mask. A failed or all-ones read sets
`_runtimeIRQMaskFailed` and returns `true`. That fail-closed behavior avoids
silently discarding a possibly local interrupt, but on a shared line it can
also claim an interrupt whose ownership was not established. Changing that
return policy without proving how the device line is deasserted/replayed could
instead leave an asserted line and cause repeated filters. This increment does
not choose between those risks.

## Evidence model

`tests/test_intx_ownership.cpp` is a host-only classifier, not a production
policy and not an IOKit callback. It distinguishes:

- `Blocked`: PM access is blocked or the source is stopped; no probe is allowed.
- `Indeterminate`: the QCA cause cannot be read, is all-ones, or PCI Status
  evidence conflicts with the QCA cause.
- `NotOurs`: a valid QCA cause has no firmware/CE source bits and there is no
  contradictory PCI Status evidence.
- `Ours`: valid QCA firmware/CE cause bits are present and any available PCI
  Status evidence does not contradict them.

PCI Status Register bit 3 (`0x0008`) is treated only as corroborating evidence.
It cannot upgrade a failed QCA cause read into `Ours`, nor override a readable
QCA cause with no relevant bits. A status read that is unavailable is not
silently treated as clear. The classifier intentionally returns no filter
boolean: mapping `Indeterminate` to claim/ignore/defer requires platform
interrupt-controller evidence.

## Required platform evidence before production changes

1. Confirm the actual PCI function/header type and whether bridge forwarding
   affects the observed Status bit on the target topology.
2. Determine whether `configRead16(kIOPCIConfigStatus)` is safe, bounded, and
   permitted from this specific `IOFilterInterruptEventSource` filter context;
   the public API contract alone does not establish that.
3. Capture QCA cause, PCI Status bit 3, and physical INTx assertion/deassertion
   together for local and unrelated shared-line interrupts.
4. Verify the exact semantics of filter `true`/`false`, work-loop action,
   device-side mask/readback, cause clear, and interrupt reassertion on the
   target macOS version.
5. Only then define an explicit production policy for `Indeterminate`.

## Invariants retained

- No PCI configuration read is added to the filter.
- No CE ACK or queue service is permitted before device-side mask success.
- MSI deferred-wake lifecycle and `_runtimeIRQWakePending` semantics are
  unchanged.
- PM-blocked/stopped paths do not access device registers.
- DMA quarantine remains fail-closed.

## Validation boundary

The test validates only the pure evidence classifier. It does not model PCIe
bridge routing, IOKit filter scheduling, electrical INTx level behavior, or
hardware replay. A macOS Kext build/load and physical shared-INTx test remain
required before any production-path change.
