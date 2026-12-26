# R07-L — runtime IRQ provider metadata and capture

## Scope

R07-L adds observational metadata for the `IOFilterInterruptEventSource`
created by `startRuntimeWorkerIRQ()`. It does not change Filter decisions,
interrupt masking, CE acknowledgement, PM behavior, or MSI/INTx ownership.

## Captured properties

After the event source is allocated, the driver records:

- `Ath10kRuntimeIRQAutoDisable`: `getAutoDisable()` from the actual event source.
- `Ath10kRuntimeIRQProviderType`: result of the provider's public
  `getInterruptType(_irqIndex, ...)` API, or `0xffffffff` if unavailable.
- `Ath10kRuntimeIRQProviderTypeName`: `edge`, `level`, `pci-messaged`, or
  `unknown`. `pci-messaged` reflects the IOPCIDevice public type bit (tested as a bitmask); it is not
  interpreted as an INTx trigger mode.
- `Ath10kRuntimeIRQMetadataValid`: whether provider type lookup succeeded.

Metadata lookup failure is diagnostic only. It does not abort runtime startup
or alter event-source enablement. The source's auto-disable value is captured
independently and remains useful even when provider type lookup fails.

The existing capture script allowlist now includes these fields and the
runtime event-source/armed/mask status properties. It continues to omit
unrelated IORegistry data.

## Interpretation cautions

- `getAutoDisable()` reports the event source setting; it does not prove that
  the physical shared line was deasserted after a failed QCA MMIO access.
- `getInterruptType()` reports the provider's type for the selected source. It
  does not reveal the complete interrupt-controller implementation or prove
  edge replay / level retrigger behavior.
- A value of `pci-messaged` identifies the PCI messaged interrupt mode, not an
  INTx line's edge/level behavior.
- IORegistry snapshots are not a time-ordered hardware trace. Counter deltas
  indicate observed driver events between samples, not physical line state.

## Validation boundary

Host tests validate property publication and capture allowlisting. Only a
macOS run on the target machine can establish the actual values. No Kext build,
load, or hardware interrupt test is claimed by this change.
