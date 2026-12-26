# R08-G — Peer identity invalidation for RX fragment reassembly

## Finding

R08-F invalidated `RXReorder` queues when a peer mapping was removed or remapped,
but `RXDefrag` had a separate per-TID reassembly table. A fragmented MPDU can
leave plaintext fragments in an active `RXDefrag::Entry` even when there is no
BA session for that TID. Clearing BA state alone therefore did not clear every
piece of old-peer RX state.

The parser commits peer MAP/UNMAP events while draining the shared runtime event
queue. RX completion service runs later in the same WorkLoop-gated runtime pass.
That ordering provides a safe observation point: invalidate fragment state
before the next HTT RX completion is consumed.

## Change

- The original implementation used one connection-wide
  `peerIdentityGeneration` and reset every TID on any peer transition. This was
  over-broad: an unrelated firmware peer could invalidate the AP's fragments.
- The implementation is superseded by per-peer identity epochs. Each RX
  indication captures the epoch for its indicated peer; each defrag entry also
  records that peer's epoch.
- A stale fragment invalidates only the affected TID entry when that TID is
  next processed. Unrelated peer transitions do not clear other TID entries.
- The aggregate `peerIdentityGeneration` remains diagnostic only; RX validity
  checks use `peerIdentityGenerations[peerId]`.
- Runtime ordering remains `drainWMIRuntime()` before `serviceHTTRx()`, so a peer
  lifecycle event parsed in that pass is observed before subsequent RX service.

## Invariants

1. BA reorder generation and peer identity generation remain separate domains.
2. Peer unmap/remap invalidates complete-frame reorder queues (R08-F) and
   the matching peer/TID fragment entry; unrelated peers and TIDs are retained.
3. A pending RXDefrag entry carries its peer epoch and is checked before it can
   be continued or committed as a completed fragmented MSDU.
4. No DMA ownership, refill, Ring/Index publication, PN acceptance, or packet
   delivery order is changed.
5. No new per-frame allocation or kernel-stack buffer is introduced.

## Validation

- Host RX pipeline test verifies that changing one peer's epoch invalidates
  only that peer's entry and preserves an unrelated peer's TID entry.
- RX entry generation is checked before continuing a fragmented MSDU.
- Source-contract tests verify per-peer epoch capture and comparison, and that
  runtime drains control events before RX completion service.
- Python test suite: 271 passed, 26 subtests passed.
- Host stack checks: 16 KiB passed; maximum measured frame 1312 bytes at O0 and
  1008 bytes at O2.
- RX pipeline, network RX, and RX refill C++ tests compiled with C++17,
  `-Wall -Wextra -Werror`, AddressSanitizer, and UndefinedBehaviorSanitizer and
  executed successfully.
- Shell/Python syntax checks passed.

## Limits

This validates host-side state and source ordering. It does not prove firmware
RX indication ordering or peer-ID reuse timing on a physical QCA device. The
current driver serializes peer event parsing and RX service through the runtime
WorkLoop; this assumption must remain true if those paths are moved to separate
workers. No macOS Kext build, symbol check, Kext load, or physical hardware test
is claimed. The build environment lacks `xcrun` / the macOS SDK.
