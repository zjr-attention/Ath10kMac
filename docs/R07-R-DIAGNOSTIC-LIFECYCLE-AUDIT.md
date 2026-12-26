# R07-R — Diagnostic generation lifecycle audit

## Scope and provenance

This audit is against the recovered `Ath10kMac-restructured-20261221` source snapshot, specifically `src/kext/Ath10kPCIDevice.cpp`, `src/kext/Ath10kPCIDevice.hpp`, `src/runtime/Ath10kRuntime.cpp`, and `src/runtime/Ath10kPower.cpp`. It is **not** a claim that this recovered snapshot contains the complete R07-N through R07-Q cumulative source state. The accompanying checks are source-contract checks against this snapshot, not a substitute for applying the complete cumulative patch chain.

No production C++ is changed in R07-R.

## Findings

### 1. `Ath10kPMDriverGeneration` is not a driver-instance generation

`Ath10kPCIDevice::start()` publishes:

```cpp
setProperty("Ath10kPMDriverGeneration", getRegistryEntryID(), 64);
```

`getRegistryEntryID()` identifies the IORegistry entry. It is useful for correlating a physical/provider entry, but it is not evidence of a newly constructed `Ath10kPCIDevice` object. A rematch can create a new driver instance for the same provider entry. Do not alias this property to the proposed `Ath10kDiagnosticGeneration`, and do not use it to decide whether per-instance counters may be differenced.

### 2. Runtime teardown is not the same boundary as object destruction

`endWMIRuntime()` returns immediately when both `_wmiLive.prepared` and `_wmiLive.active` are false. Otherwise it stops the worker IRQ, finishes runtime power, pauses RX reserve, drops the network link, marks runtime state failed, stops CE IRQ, quiesces the target, wipes connection/security state, and publishes diagnostics.

This function can be reached from timer/IRQ failures and power-control paths. It is therefore a runtime-session transition, not proof that the IOKit service object has been destroyed or replaced. A diagnostic generation must not increment merely because `endWMIRuntime()` ran.

`controlPMTeardown()` sets `_pmStopping`, blocks I/O, and runs quiesce/DMA isolation. `stop()` and `free()` both call `preparePowerTeardown()` and subsequently drain/release runtime resources. `stop()` may queue a provider rematch only after safe DMA release. The next driver object is the appropriate new object-instance boundary; a runtime restart inside the same object is not.

### 3. Existing IRQ counter reset is a narrower boundary

`prepareIRQParity()` explicitly resets `_irqObservedCount` to zero. That reset can occur as part of IRQ preparation and is not, by itself, a new driver object. If a capture spans this reset, a monotonic object-instance generation alone will not explain the counter discontinuity. Either:

- publish a separate IRQ-counter epoch that changes before/with this reset; or
- stop/reset the capture window when IRQ preparation begins; or
- keep the counter's decrease ambiguous and withhold its aggregate total.

Do not silently treat every counter decrease as wrap or every reset as a new driver generation.

### 4. Current IORegistry publishing is not an atomic multi-property snapshot

`publishDiagnosticProperties()` calls several independent `setProperty()` operations, including nested WMI/runtime properties and quarantine/status fields. A capture process reading properties sequentially can observe values from different publication moments. A generation property written first or last does not make the rest of those independent writes atomic.

Before a production generation field is used to authorize deltas, define a snapshot protocol. At minimum, publish a monotonically changing snapshot sequence around a bounded update and require readers to observe the same stable sequence before and after reading all fields (seqlock-style retry). The writer must obey the platform's concurrency and property-publication constraints; do not assume `setProperty()` calls form a transaction. If a consistent snapshot cannot be guaranteed, the analyzer must continue to mark the sample as potentially mixed and withhold conclusions that require atomicity.

## Recommended model (not implemented)

Keep three concepts separate:

1. **Provider identity** — IORegistry entry identity, suitable for correlating the physical PCI provider.
2. **Driver object generation** — a nonzero identifier assigned once to each newly constructed/matched driver object and never reused within the capture domain.
3. **Counter epoch** — a per-counter-family epoch changed before any explicit reset of those counters while the same driver object remains alive.

A fourth value, **snapshot sequence**, is needed if multiple properties are read independently and must represent one coherent sample.

A future implementation must document the uniqueness domain and reboot behavior. A process-local or kernel-lifetime counter is not automatically unique across reboot. If the generation source can wrap, reset, or be reused, the analyzer must treat it as unavailable rather than infer identity.

## Required state-transition semantics

| Event | Object generation | IRQ counter epoch | Runtime session |
|---|---|---|---|
| `start()` creates a new service object | New value | Initial value | Initial / not prepared |
| `endWMIRuntime()` after runtime fault | Unchanged | Unchanged unless a counter is explicitly reset | Ends |
| WMI runtime prepares/arms again on same object | Unchanged | Unchanged unless reset | New runtime session |
| `prepareIRQParity()` resets `_irqObservedCount` | Unchanged | Must change, or capture must segment | May be bootstrapping/recovering |
| `stop()` then safe provider rematch/new object | New value on new object | Initial value on new object | Initial |
| DMA quarantine prevents safe rematch | No new object is implied | No reset is implied | Stopped/quarantined |

## Acceptance criteria before production wiring

- [ ] Do not reuse `Ath10kPMDriverGeneration` as object generation.
- [ ] Identify every diagnostic counter and every write/reset site, including atomic increments in interrupt context.
- [ ] Define whether each counter is per-object, per-runtime-session, per-IRQ-preparation, or lifetime cumulative.
- [ ] Publish epoch changes before exposing reset counter values.
- [ ] Define a coherent snapshot/read protocol or explicitly preserve mixed-snapshot uncertainty.
- [ ] Verify generation allocation is nonzero, collision-resistant within its documented domain, and not reused on rematch.
- [ ] Keep IRQ Filter bounded: no allocation, logging, or `setProperty()` from interrupt filter context.
- [ ] Add tests for runtime stop/restart without object replacement, IRQ counter reset, rematch, failed teardown/quarantine, generation change during capture, and torn snapshot retry.

## Safety boundary

This work does not alter interrupt ownership, event-source masking, CE acknowledgement, PM teardown, DMA quarantine, or hardware resource lifetime. It does not prove that IOKit property reads on the target macOS version can implement the proposed snapshot protocol. Those details require SDK/API review and target-machine validation before production integration.
