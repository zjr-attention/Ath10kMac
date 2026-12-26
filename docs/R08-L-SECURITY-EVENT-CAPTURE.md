# R08-L — Security command / CE event diagnostics and capture

## Scope

R08-L adds low-sensitivity timing metadata for the existing PTK/GTK
`INSTALL_KEY` state machine and a macOS `ioreg` JSONL snapshot collector. It is
intended to gather evidence on a real QCA device; it does not claim a firmware
cross-CE ordering guarantee and does not change the acceptance rules for
`SEC_IND`.

## Production instrumentation

The driver publishes the following protocol metadata through
`publishConnection()`:

- command attempts, successful CE3 submissions, CE3 ownership completions;
- total, accepted, ignored, and duplicate HTT `SEC_IND` counts;
- host-local command serial, PTK/GTK phase, Peer ID, cipher, security
  generation, RX key epoch, and Peer identity generation;
- monotonic `uptimeNS()` timestamps for attempt, submit, CE3 completion,
  every SEC_IND observation, accepted install SEC_IND, and Phase-4 Echo, plus
  the measured submit/completion/indication deltas;
- whether the observed CE3 completion timestamp preceded the latest SEC_IND;
- whether the command is currently in flight and its active phase;
- the Phase-4 WMI Echo response timestamp and latency measured from the
  Phase-4 Echo command submission.

`recordSecurityCommandCE3Completion()` reconciles the CE3/SEC_IND order when
CE3 is the later host-observed event. `commitConnectionHTT()` performs the
corresponding reconciliation when SEC_IND is later. This avoids a diagnostic
false negative caused solely by which worker event happened to be serviced
first. The timing fields describe host-observed timestamps, not firmware
transmit timestamps or a hardware trace.

The Phase-4 Echo is separately timestamped as a CE2/WMI event. It is **not**
a CE1 flush barrier and is not used to correlate an older `SEC_IND` with a new
command. The host-local `securityCommandSerial` is not carried on the wire.

No key bytes, EAPOL payloads, MICs, packet numbers (PN), replay counters, or
frame contents are published by these diagnostics.

## Capture tool

Run on the Mac after installing the matching diagnostic Kext:

```sh
python3 scripts/capture-security.py --count 600 --interval 0.25 --output security-events.jsonl
```

Options:

- `--count`: 2–100000 snapshots; default 120.
- `--interval`: 0.05–3600 seconds; default 0.25.
- `--output`: JSONL file; stdout if omitted.

The script invokes `ioreg -r -c Ath10kPCIDevice -l -w 0` and copies only an
explicit allowlist. It refuses to continue if the seven required event
counters are absent. Optional timing fields remain absent/unknown when the
running Kext does not publish them.

Each JSONL record includes UTC wall time and a host monotonic sample time for
correlating the capture with external logs. These host clocks are a different
clock domain from the driver's `uptimeNS()` values and must not be directly
subtracted from one another.

Counter deltas are deliberately conservative. A decrease is marked
`decrease-wrap-or-reset-ambiguous` and its delta is withheld. A nondecreasing
pair is only a candidate delta: a reset followed by enough increments could
still look nondecreasing. Snapshots can miss short-lived state transitions and
multiple commands between samples; the cumulative counters help expose some
of that activity, but the file is not a lossless event stream.

## Suggested capture procedure

1. Start capture before associating to the AP.
2. Complete an initial WPA2 connection and retain the JSONL file.
3. Capture a Pairwise Rekey and a Group Rekey separately if the AP permits
   them; do not assume the AP's rekey schedule.
4. Capture a disconnect/reconnect cycle in a separate file.
5. Preserve the matching kernel log and note AP model/firmware, driver build,
   macOS build, and the test action times in a separate text note. Do not put
   passphrases or key material in the note.

For each transaction, inspect `serial`, `phase`, `peer`, `cipher`,
`securityGeneration`, `rxKeyEpoch`, `peerIdentityGeneration`, the event
counters, and the driver timestamp fields. Use
`LastAcceptedSECIndicationNS` for install-ack ordering; the generic
`LastSECIndicationNS` also includes NONE/clear indications. Compare driver timestamps only
within the same driver uptime epoch. A serial change is a host-side observation,
not a firmware transaction identifier.

## Interpretation limits

- CE3 ownership completion is not proof that all old CE1 indications have been
  flushed by firmware.
- A CE2 Phase-4 Echo reply is not proof that CE1 has no older `SEC_IND` pending.
- CE1/CE2/CE3 host polling order does not prove firmware production order.
- A late same-peer/same-cipher/same-phase `SEC_IND` remains indistinguishable
  from the current transaction without a documented wire token or a proven
  firmware barrier.
- The timestamp deltas are measured around host handling and include host
  scheduling, DMA visibility, and worker latency; they are not radio-airtime
  or firmware-internal latency measurements.
- An empty/missing property is unknown, not zero and not evidence that the
  corresponding event did not occur.

## Validation

- `tests/test_security_trace.py` validates the property allowlist, parser,
  ambiguous counter-decrease handling, and source wiring.
- `tests/test_connection.cpp` covers CE3-before-SEC_IND and SEC_IND-before-CE3
  observation orders through the shared production helper.
- `tests/test_wmi_echo.cpp` verifies that the Phase-4 Echo response receives a
  timestamp and latency without changing the Echo acceptance protocol.
- Host tests do not validate real IOKit property publication timing, actual
  QCA firmware event scheduling, macOS Kext loading, or physical hardware.
