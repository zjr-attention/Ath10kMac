# R08-D — RX reorder and downstream delivery audit

## Scope

Audit the state boundary after R08-C: HTT completion ownership commit, RX batch
reorder, key-epoch validation, PN acceptance, EAPOL enqueue, and Ethernet packet
allocation/delivery. This change adds source-contract regression tests and does
not alter production C++.

## Findings

1. `serviceHTTRxOne()` advances the HTT ring write/read indices, status index,
   address ownership, and pending completion count before committing defrag and
   RX-batch diagnostics. `finishNetworkRX()` is called after these operations.
   Reorder and network delivery therefore cannot cause the same HTT completion
   to be retried.
2. `RXReorder::receive()` owns only post-completion ordering state. It either
   releases the current batch, queues a bounded copy, or records a drop. A clone
   allocation failure does not publish a queue slot or advance the sequence
   head. Later traffic / reorder timeout may recover the gap; the dropped MPDU
   itself is not replayed by the RX completion worker.
3. The reorder queue has a 1 MiB byte budget and a derived held-batch cap. The
   per-slot copy is created before the slot pointer and pending count are
   published.
4. Secure RX does not update the non-secure retry/sequence cache in the reorder
   path. The queued batch retains `rxKeyEpoch`; release checks it before calling
   `acceptSecureRX()` exactly once for the MPDU. The PN gate therefore runs in
   ordered release, not at arrival time, and stale-key batches are dropped.
5. EAPOL queue insertion and Ethernet packet allocation/input occur only after
   `acceptSecureRX()` succeeds. A local packet allocation failure consumes the
   already accepted MPDU and drops that MSDU; it is not a DMA refill failure and
   must not roll back PN or reorder state.
6. `RXReorder::poll()` can release queued batches later. This is intentionally
   separate from the original HTT completion transaction; queued copies are
   owned by the reorder engine and destroyed on release/discard/reset.

## Important limits / follow-up

- These are source-level ownership and ordering conclusions. They do not prove
  IOMemoryDescriptor, mbuf, or IONetworkInterface runtime behavior on macOS.
- No production change was justified by this audit. Changing reorder progression
  on clone/allocation failure without packet-capture and real BA-session evidence
  could make the queue less live or violate ordering.
- Continue checking teardown/key-change paths for queued-batch destruction and
  ensure no queued batch survives a security epoch transition.
- The one-TID-per-HTT-completion transaction assumption from R08-B remains an
  explicit firmware-format assumption; this audit does not validate it.

## Validation

`tests/test_rx_reorder_delivery_contract.py` adds source-contract checks for
ownership ordering, bounded clone publication, secure PN/epoch ordering, and
post-acceptance packet/EAPOL side effects. These checks are not hardware tests.
