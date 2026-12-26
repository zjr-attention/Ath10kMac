# R08-I — Peer bookkeeping and SEC_IND generation audit

## Scope

Audit the R08-H peer identity epoch against tracked-peer bookkeeping, duplicate
MAP / unknown UNMAP behavior, and HTT `SEC_IND` acknowledgement matching.
No production C++ behavior is changed in this revision.

## Peer bookkeeping findings

- `peerIDs` and `peerCount` track the configured AP peer, not every firmware
  peer. This is consistent with the current Ethernet station connection model;
  group / unrelated peer MAP and UNMAP still advance the global
  `peerIdentityGeneration` so queued RX metadata is invalidated.
- A duplicate MAP for an already tracked AP peer does not increment
  `peerCount` a second time. It does advance the global identity epoch, which
  conservatively invalidates queued RX metadata.
- An unknown UNMAP does not decrement `peerCount`; it increments the unknown
  diagnostic and advances the global identity epoch.
- A tracked UNMAP clears the tracked bit, decrements the count once, retires
  the ID for teardown's late key-clear handling, and invalidates BA / Defrag.
- A subsequent MAP clears the retired bit before the ID can be considered
  current again. This prevents a retired-ID-only late clear from matching.

Host regression coverage was added for duplicate MAP, unknown UNMAP, tracked
UNMAP, and same-ID MAP reuse. These tests validate host bookkeeping, not the
firmware's event ordering guarantees.

## SEC_IND acknowledgement limitation

The captured 36-byte QCA6174 `SEC_IND` layout contains a peer ID and cipher /
cast indication. It does not contain the host's `securityGeneration`,
`rxKeyEpoch`, WMI command ID, CE transaction ID, or another operation token.
The current validator binds non-NONE indications to the expected cipher,
security phase, submitted state, and currently mapped peer. The commit path
then sets `securityAck` for that phase.

Consequently, a delayed indication from an earlier key operation for the same mapped peer
and same cipher can be indistinguishable from the current
acknowledgement. A host-only generation comparison cannot solve this because
the generation is not present in the received message. The new C++ regression
case deliberately demonstrates this ambiguity; it does not bless the result
as safe.

The NONE / key-clear path has a related identity limitation: peer ID reuse can
make a delayed indication difficult to attribute to an earlier or current
mapping if the firmware reuses the same ID before all related messages are
observed. The retired-ID bitmap helps only while the ID remains retired; it is
not a firmware-provided generation.

## Why production behavior is unchanged

Changing the acknowledgement predicate without a documented ordering contract
could reject legitimate firmware indications and stall key installation or
teardown. Conversely, accepting a same-peer indication as an acknowledgement
cannot prove it belongs to the current command. A safe production change needs
at least one of:

1. A firmware guarantee that `SEC_IND` is ordered after the corresponding key
   command and cannot be delayed across a subsequent operation;
2. A firmware flush / synchronization barrier that drains earlier indications
   before a new key operation is submitted;
3. A documented wire field or command correlation token;
4. Captured CE1/CE2 traces proving the required ordering for the supported
   QCA6174 firmware build, plus a host implementation of that barrier.

Do not invent a `SEC_IND` generation field or infer a transaction ID from the
peer ID, cipher, cast, or local security phase.

## Validation boundary

The new host tests cover bookkeeping invariants and preserve the known
SEC_IND ambiguity as an explicit regression. They cannot establish CE ordering,
firmware queue flushing, or real-device event delivery semantics. No Kext load
or physical hardware test is claimed by this audit.
