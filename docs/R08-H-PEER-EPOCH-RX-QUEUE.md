# R08-H — Peer identity epoch for queued HTT RX indications

## Finding

R08-F and R08-G invalidated already-consumed RX reorder and defragmentation
state when `PEER_UNMAP` or a peer-ID remap was processed. They did not tag RX
metadata that had already been queued in `RxSetupState` but whose DMA buffers
had not yet been consumed.

A queued indication carries a numeric peer ID. If the host parses that
indication, then parses `PEER_UNMAP` and a `PEER_MAP` reusing the same numeric ID
before `serviceHTTRxOne()` consumes the completion, a current `mappedPeer()`
check alone cannot distinguish the old queued indication from traffic belonging
to the new mapping.

## Change

- Add `RxSetupState::mpduPeerGeneration[]`, parallel to `mpduPeer[]`.
- Maintain `peerIdentityGenerations[peerId]`, advancing only the peer named by
  each firmware `PEER_MAP` / `PEER_UNMAP`, including untracked/group peer IDs.
  The aggregate `peerIdentityGeneration` is diagnostic only.
- Snapshot the indicated peer's generation when each supported RX indication
  format is parsed: legacy `RX_IND` (type 1), explicit PADDR
  completion (type `0x12`), and `RX_FRAG_IND` (type `0xa`).
- Copy the captured epoch into the per-completion `RxServiceScratch` while
  collecting metadata.
- Before calling `deliverNetworkRX()` or modifying `RXDefrag`, compare every
  logical MPDU's captured epoch with the current generation for that same peer.
- If any item is stale, fail the transactional RX batch and stage a Peer drop
  for each stale logical MPDU. Do not run defrag, reorder, security acceptance,
  or network delivery for that batch.
- Still complete the existing buffer refill, Ring/Index publication, and
  software DMA ownership commit. A stale peer indication is a consumed RX
  packet, not a reason to retry the same DMA completion.

## Invariants

1. Per-peer identity generation is separate from BA session generation.
   Changes to one peer cannot stale queued indications for another peer.
2. The epoch is captured at indication-parse time, not DMA-consumption time.
3. A queued indication observed before a later peer invalidation cannot be
   delivered after that invalidation, even if the numeric peer ID is reused.
4. Untracked/group peer map transitions also invalidate queued metadata, which
   is conservative because the station path may accept multicast from an
   explicit PADDR peer that is not represented in the unicast peer bitmap.
5. Stale RX data never enters RXDefrag, RXReorder, PN acceptance, EAPOL, or the
   Ethernet queue.
6. DMA refill and ownership progression remain unchanged and fail-closed.
7. A stale batch's diagnostic Peer drops are transactional: they are committed
   only after the DMA ownership commit, and are discarded if refill fails.

## Protocol limits

The host-side epoch is not a firmware-provided identity token. The defined
QCA6174/older-ath10k RX descriptor layout has no explicit peer-generation field;
the Linux `htt.h` description says the base firmware descriptor is filled on
host from the HTT RX indication. The RX indication and peer MAP/UNMAP are
separate HTT T2H message types. This patch therefore closes the observable
host-queue window: an indication parsed before a subsequent peer invalidation
is rejected when later consumed.

It cannot independently identify an old completion that firmware might deliver
only after the same numeric peer ID has already been reused and after the host
has parsed the new mapping event. Such a completion
would be stamped with the current host epoch. No descriptor bit or generation
field has been established to distinguish it. Do not claim this remaining case
is solved without a firmware ordering guarantee, an explicit firmware flush
barrier, or a hardware trace proving the relevant QCA6174 behavior.

Relevant upstream ABI references:

- Linux ath10k HTT message handler (`RX_IND`, `PEER_MAP`, `PEER_UNMAP`):
  https://linux.googlesource.com/linux/kernel/git/torvalds/linux/+/3abe3d0223dd1ceb3af6543b71db3856762603a8/drivers/net/wireless/ath/ath10k/htt_rx.c
- Linux ath10k HTT descriptor definitions (QCA6174 v1 descriptor and base
  descriptor comment):
  https://linux.googlesource.com/linux/kernel/git/torvalds/linux/+/3abe3d0223dd1ceb3af6543b71db3856762603a8/drivers/net/wireless/ath/ath10k/htt.h
- Linux ath10k RX descriptor field definitions:
  https://linux.googlesource.com/linux/kernel/git/dhowells/linux-fs/+/refs/heads/afs-dns/drivers/net/wireless/ath/ath10k/rx_desc.h

## Validation

- C++ connection test captures a PADDR indication at peer 187 generation 41,
  unmaps unrelated peer 188, and verifies the queued AP indication remains
  current. It then unmaps/remaps peer 187 and verifies that only peer 187's
  generation advances. Unknown/group peer transitions are also covered.
- Source-contract tests verify all three RX indication formats capture the
  generation and that stale detection occurs before defrag and network delivery.
- `python3 -m pytest -q`: 276 passed, 26 subtests passed.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: 271 tests passed.
- C++17 `-O2 -Wall -Wextra -Werror` with ASan/UBSan: `test_connection`,
  `test_rx_pipeline`, `test_network_rx`, and `test_rx_refill` passed.
- Host stack checks: 16 KiB passed; maximum measured frame 1312 bytes at O0
  and 1008 bytes at O2.
- Shell syntax check and production extraction passed.

## Limits

No macOS Kext build, symbol check, Kext load, IOKit runtime, PCIe/DMA timing, or
physical QCA hardware test is claimed. The host tests validate the queued
metadata epoch and the service-path ordering, not firmware-side event ordering
or delayed completion behavior after numeric peer-ID reuse.
