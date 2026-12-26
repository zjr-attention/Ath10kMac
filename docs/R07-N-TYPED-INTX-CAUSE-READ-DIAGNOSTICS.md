# R07-N — typed INTx cause-read diagnostics and offline analysis

## Scope

R07-N extends the INTx diagnostic path with separate counters for MMIO
`Deferred`, `Denied`, and `Fault` outcomes when reading the PCIe interrupt-cause
register. The existing aggregate read-failure counter remains. All outcomes still
follow the established fail-closed policy: the filter claims/schedules the
interrupt for the existing teardown path, and no unresolved shared-line cause
is treated as positively owned. The offline analyzer reports the new counters.
No IRQ replay, mask ordering, CE acknowledgement, power-management, or DMA
semantics are changed.

## Usage

Capture on the target Mac:

```sh
python3 scripts/capture-intx.py --count 12 --interval 5 --output intx.jsonl
```

Analyze on macOS or a host with Python 3:

```sh
python3 scripts/analyze-intx.py intx.jsonl
python3 scripts/analyze-intx.py intx.jsonl --format json --output intx-report.json
```

## Reported information

- IRQ mode, provider type, provider metadata validity, and Event Source AutoDisable.
- Modular 32-bit deltas for the eight published INTx counters, including typed cause-read outcomes.
- Boolean runtime-status transitions, including Event Source presence, Armed,
  mask failure, runtime interrupt enablement, WMI runtime state, and reboot-required.
- Changes to IRQ/provider metadata during the capture window.
- Conservative findings for mask failures, cause-read failures, missing metadata,
  final not-Armed state, reboot-required state, and INTx/provider-mode mismatch.

A counter total is marked unknown if any interval lacks a valid counter pair;
the analyzer does not present a partial sum as a complete total. A one-sample
capture has no interval and therefore cannot establish counter increments.

## Interpretation limits

- A modular delta cannot distinguish a 32-bit wrap from a counter reset between
  snapshots. The capture cadence should be short enough that a full wrap is
  implausible, but this remains an assumption.
- Missing properties remain unknown; they are not coerced to false or zero.
- The typed counters distinguish AccessHook `Deferred`, `Denied`, and `Fault`
  outcomes, while all-ones remains a successful MMIO read with an invalid value.
  They do not identify the physical reason behind a `Fault`, nor prove whether
  a `Deferred` condition is transient or recoverable.
- AutoDisable is an IOKit Event Source setting, not evidence that the physical
  shared INTx line was deasserted.
- Provider metadata and counter deltas do not establish edge replay, level
  retrigger, pending delivery, or interrupt-controller behavior.
- Snapshot timestamps and deltas are not a hardware trace and cannot establish
  exact ordering among individual interrupts within an interval.

## Validation boundary

Host tests validate typed outcome accounting in the extracted IRQ harness,
JSONL parsing, counter arithmetic, status transitions, missing-data handling,
and report generation. They do not validate macOS IOKit runtime behavior. This
change does not claim a macOS Kext build/load or physical hardware test.
