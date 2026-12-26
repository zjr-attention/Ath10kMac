# R07-G — Shared INTx diagnostic counters

## Scope

This increment adds monotonic, device-lifetime counters for the existing shared
INTx filter path. It does not change filter return values, interrupt ownership
policy, MSI handling, device mask ordering, CE acknowledgement, or PM teardown.
No PCI configuration-space read is added.

## New IOKit diagnostic properties

| Property | Increment condition |
|---|---|
| `Ath10kINTxCauseReadFailureCount` | QCA `PCIeIntrCause` MMIO read returns failure |
| `Ath10kINTxCauseAllOnesCount` | QCA cause read succeeds but returns `0xffffffff` |
| `Ath10kINTxNotOursCount` | Valid QCA cause has no firmware/CE source bits; filter returns false |
| `Ath10kINTxOwnedCount` | Valid QCA cause contains a firmware/CE source bit |
| `Ath10kINTxMaskFailureCount` | Ownership was established, but the device-side mask transaction did not complete with `Granted` |

The existing `Ath10kIRQObservedCount` remains unchanged and continues to count
accepted interrupt observations across interrupt modes. The new counters are
separate because a failed/ambiguous cause read is not proof of ownership.
Counters are cumulative for the lifetime of the device instance and use the
same 32-bit atomic increment pattern as the existing IRQ observation counter.
Their IORegistry properties are refreshed from the work-loop maintenance
publisher (approximately once per second while WMI runtime is active), not from
the interrupt filter. Outside active runtime, the last published snapshot may
remain until the next lifecycle publication.
They wrap modulo 2^32; consumers must calculate modular deltas and must not
interpret the raw values as unbounded monotonic integers.

## Interpretation

- `CauseReadFailureCount` and `CauseAllOnesCount` distinguish two different
  failure classes; neither establishes that the shared line belongs to this
  device.
- `NotOursCount` records a valid negative QCA cause observation.
- `OwnedCount` records a positive QCA source observation, not a successful
  service completion.
- `MaskFailureCount` is a downstream failure after positive QCA ownership
  evidence; it must not be merged with cause-read failures.
- A counter remaining zero means only that no such event was observed during
  the measured interval; it is not proof that the platform cannot produce it.

## Validation

The host IRQ test now compiles the same extracted production runtime IRQ
methods and checks each counter branch, including cause read failure, all-ones,
valid unrelated cause, positive cause, and device-mask failure. Python tests and
the pure INTx evidence classifier are separate checks. None of these tests
establish physical shared-line assertion/deassertion or macOS IOKit replay
semantics.

The companion `scripts/capture-intx.py` samples only an allowlist of Ath10k
properties and emits JSON Lines with UTC/monotonic timestamps and modular
counter deltas. Sampling more frequently than the property refresh cadence may
produce repeated values; choose a 2–5 second interval for active runtime. It intentionally excludes unrelated IORegistry properties.

No macOS Kext build/load or hardware INTx capture was performed in this
increment. A fresh build is required before deployment.
