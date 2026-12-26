# R07-P — counter discontinuities and IRQ event-correlation boundary

## Scope

R07-P hardens the offline INTx analyzer. It does not change the production Kext,
interrupt Filter/WorkLoop behavior, shared-INTx ownership, masking, CE
acknowledgement, power management, or DMA quarantine.

## 1. 32-bit counter decrease is ambiguous

The driver publishes 32-bit cumulative counters. For two snapshots `old` and
`new`, a modular delta `(new - old) & 0xffffffff` is a useful candidate, but a
decrease can represent either:

- natural unsigned 32-bit wrap; or
- a counter reset caused by driver/device lifecycle restart or another reset
  boundary between samples.

The snapshots alone do not distinguish these cases. A value close to the
maximum followed by a small value is suggestive of wrap, but it is not proof.

The analyzer therefore:

- retains the modular candidate in the interval's `counter_deltas` field;
- marks that interval/counter as `wrap_or_reset_ambiguous`;
- withholds the aggregate total for that counter (`null` / `unknown`) if any
  interval has a decrease;
- continues to report valid zero and positive totals when all intervals are
  complete and non-decreasing; and
- never substitutes a partial sum for a complete total.

A future capture format could improve attribution by publishing a stable
per-device-instance generation or boot/lifecycle identity. Until production
publishes such an identity with defined reset semantics, the analyzer must not
infer reset vs wrap from value shape, timestamps, driver version, or IRQ mode.

## 2. Filter and WorkLoop Action are not a one-to-one event stream

The existing capture contains periodic IORegistry snapshots of cumulative
counters and status. It does not contain an event identifier that travels from
`runtimeIRQFilter()` into `runtimeIRQAction()`.

`IOFilterInterruptEventSource` returning `true` requests WorkLoop action
processing; it does not prove that the action has already run. Multiple filter
notifications may be coalesced before an action runs. Consequently:

- filter-accepted count minus action-entry count is not a trustworthy pending
  queue depth;
- action count cannot be paired one-for-one with filter count;
- snapshots cannot establish the ordering of individual mask, CE-service, or
  teardown events; and
- current typed cause-read counters classify observations, not complete IRQ
  lifecycles.

Do not add inferred per-event joins to `analyze-intx.py` based on adjacent
snapshot deltas.

## 3. Requirements before adding lifecycle telemetry

Any future production instrumentation should first define:

1. **Ownership:** which context owns each lifecycle transition and its state.
2. **Coalescing semantics:** how multiple filter notifications represented by
   one WorkLoop action are reported without inventing one-to-one pairing.
3. **Stage boundaries:** filter accepted, action entered, device mask confirmed,
   CE service entered/completed, rearm completed, and teardown reason.
4. **Generation semantics:** a device-instance/lifecycle generation that changes
   at a documented reset boundary and is captured with every published sample.
5. **Concurrency:** Filter-side updates remain bounded and allocation-free; no
   logging, dynamic allocation, or IORegistry `setProperty()` from Filter.
6. **Failure semantics:** missing stages, failed mask, PM block, and teardown
   remain distinguishable; no telemetry path changes fail-closed behavior.

A WorkLoop-owned stage record plus a lightweight Filter observation sequence
may be evaluated later, but it must not claim per-interrupt identity when the
IOKit event source has coalesced notifications. MSI and shared INTx semantics
must be validated separately on the target macOS version and hardware.

## Validation boundary

The focused Python tests validate only offline report semantics. They do not
validate IORegistry publication timing, IOKit event-source scheduling, physical
interrupt delivery, macOS Kext build/load, or hardware behavior.
