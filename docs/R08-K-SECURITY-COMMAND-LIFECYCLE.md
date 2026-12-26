# R08-K — INSTALL_KEY command lifecycle and phase binding

## Scope

This revision makes the host-side lifecycle of each PTK/GTK `INSTALL_KEY`
command explicit. It does **not** claim to correlate an HTT `SEC_IND` with a
firmware command: the indication still carries no command serial, host security
generation, or transaction token.

## Production changes

`ConnectionState` now tracks:

- `securityCommandSerial`: a nonzero host-local serial incremented for each
  submitted PTK/GTK install command; diagnostic/state-machine bookkeeping only;
- `securityCommandPhase`: the PTK/GTK phase captured when that command is
  submitted;
- `securityCommandInFlight`: true from successful CE3 submission until both
  CE3 ownership has returned and the matching local phase has observed
  `SEC_IND`.

The HTT validator accepts a non-NONE install indication only when all existing
checks pass (secure connection, connected install phase, mapped peer, expected
cipher/cast, generic submitted state) **and** the explicit security command is
in flight for the same phase. The tracker is armed only for phases 1/2, not the
phase-3 controlled-port command or phase-4 Echo barrier.

The connection worker keeps the two independent completion facts separate:

1. CE3 source consumption / WMI credit completion, which clears `wmiOwned`;
2. HTT `SEC_IND`, which sets `securityAck`.

It advances the phase only after CE3 ownership is returned and `securityAck` is
set. It then clears the local tracker before advancing. If submission fails,
the tracker is rolled back. If cancellation drains the CE3 command before
entering disconnect, the tracker is invalidated. Terminal secret wiping also
clears it.

## Rekey serialization

Existing UserClient admission already rejects a new Pairwise/Group rekey unless
the connection is authorized, phase 5 is complete, no WMI command is owned, and
no rekey is active. Initial `InstallKeys` is accepted only before security
phases begin and only with the exact M3 delivery token. The new tests pin these
admission conditions and the no-overlap state-machine invariant.

## What this fixes and what it does not

Fixed:

- A syntactically valid `SEC_IND` can no longer acknowledge a key phase merely
  because an unrelated connection command happened to set the generic
  `submitted` flag.
- A phase-mismatched or orphan indication is rejected before commit.
- Local phase advancement is explicitly gated by both CE3 ownership return and
  the HTT indication.
- PTK/GTK operations remain serialized; pairwise and group rekeys cannot
  overlap through the public control path.

Not fixed:

- A delayed old `SEC_IND` for the same still-mapped peer and same cipher/cast
  can still satisfy a later same-phase transaction. The host serial is not
  present on the wire and is not compared with the indication.
- CE3 completion, a CE2 Echo, and CE1 ring emptiness do not establish a firmware
  cross-CE flush unless the firmware contract explicitly says so.
- This change does not prove the ordering of CE1/CE2/CE3 DMA delivery.

Do not describe `securityCommandSerial` as a firmware correlation ID or as a
solution to stale same-phase indications. A production solution to that
remaining limitation requires a documented firmware sequence/barrier or a
correlation field, supported by QCA firmware evidence.

## Validation

- Python source-contract tests cover phase binding, submission/rollback,
  dual-completion ordering, rekey serialization, M3-gated initial install, and
  the fact that the local serial is not treated as a wire token.
- `tests/test_connection.cpp` exercises the production connection worker with
  delayed CE1 indication after CE3 ownership has returned; it verifies the
  phase does not advance until the indication arrives and the later Echo
  barrier still gates authorization.
- `tests/test_security_disconnect.cpp` covers orphan and mismatched-phase
  indication rejection, and confirms parsing an indication does not consume
  independent CE3 ownership.
- These are host tests with mocked CE/IOKit behavior. They do not validate real
  firmware scheduling, macOS Kext loading, or physical QCA hardware.
