# R08-F — Peer identity invalidation for RX reorder sessions

## Finding

`clearPeerBA()` is used for both peer remap and peer unmap. Before R08-F it cleared
only the BA window/sequence metadata. `RXReorder::poll()` interpreted any inactive
BA window as DELBA and drained the buffered frames in sequence order. That behavior
is valid for DELBA, where the peer remains valid and firmware has ended the BA
agreement, but is unsafe after peer identity has been removed or reused.

A queued batch can otherwise be delivered after its peer mapping is no longer
valid. Link teardown often resets the whole reorder object, but that is not a
sufficient invariant for remap/unmap paths where the controller may still be live
or where the next poll occurs before the higher-level failure path completes.

## Change

- Add `BASession::discardPending`, default false.
- `clearPeerBA()` sets `discardPending`, clears the active window/sequence state,
  and advances the BA generation for each matching peer/TID.
- ADDBA commit clears `discardPending` and advances generation again. This ensures
  an old reorder queue is invalidated even if the BA slot is reused before the
  next maintenance poll.
- `RXReorder::poll()` checks `discardPending` before DELBA handling and wipes /
  destroys queued batches without release. Generation mismatch remains a second
  defense for a new ADDBA reusing the slot.
- DELBA itself does not set `discardPending`; the existing ordered-drain behavior
  remains unchanged.

## Invariants

1. Peer unmap/remap never releases queued batches belonging to the old identity.
2. BA slot reuse cannot make an old queue appear to belong to the new peer/TID.
3. DELBA retains its distinct ordered-drain behavior.
4. Existing `RXBatch` wipe-before-destroy behavior remains in force.
5. No DMA ownership, PN, key epoch, or network delivery ordering is changed.

## Validation

- Host RX pipeline regression: queue a later MPDU, invalidate the peer, poll, and
  verify that the queued MPDU is destroyed without release.
- Slot-reuse regression: queue an old-peer MPDU, unmap, commit a new peer/TID
  generation before poll, and verify generation mismatch discards the old queue.
- Existing DELBA regression continues to verify ordered drain.
- Python source-contract tests, host stack checks, and RX pipeline/network/refill
  C++ tests with AddressSanitizer and UndefinedBehaviorSanitizer.

## Limits

These tests validate host-side state transitions, not firmware event ordering on a
physical QCA device. The driver still needs real-hardware traces to confirm the
relative timing of peer unmap, BA notifications, and RX indications for supported
firmware revisions. No macOS Kext build/load or hardware test is claimed here.
