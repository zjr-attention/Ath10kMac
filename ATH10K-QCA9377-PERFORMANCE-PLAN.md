# Ath10k QCA9377 Performance, Reliability & Security Plan

**Revision:** 2026-12-29  
**Status:** P0 remediation in progress (2026-12-31). P0-01 safe fallback is implemented; P0-02 is implemented (RX reserve pool, explicit fail-closed fault taxonomy, verified packet-level drop paths, bounded App-triggered rebuild policy); P0-03 is default-on and load-verified on one machine, with the macOS 11 binary export still source-level only. P1-A (CE1 independent RX pool with batched repost) is implemented; the 128-buffer comparison still needs hardware measurements. P1-B (TX hot-path MMIO) is implemented: the per-packet CE4 path now reads two indices and runs the full snapshot on a bounded cadence, keeping the doorbell readback. P1-C (TX software slot window) is implemented: 128 slots is the default, 16/32/64 stay as regression configurations and 256 is configurable for evaluation only; the throughput benefit still needs hardware measurements. P1-D (Runtime scheduling fairness) is implemented: per-pass time budget with weighted class slices (WMI 25% / RX 75% / TX 100%), explicit per-class item quotas, and a post-unmask cause recheck that closes the MSI lost-wakeup window; per-pass duration, per-class service counts, truncations and starvation are recorded (diagnostic builds only). P1-E reorder memory is implemented: the fixed-size `RXBatch` copy is replaced by compact variable-length entries billed by actual payload bytes, keeping the global 1 MiB cap and adding a 256 KiB per-BA-session fairness quota; reorder delivery now goes through a borrowed `RXFrames` view and sequence/duplicate/timeout/DELBA semantics are unchanged. P1-E DMA-address lookup is implemented: arithmetic mapping is impossible after per-buffer migration, so returned addresses resolve through a 4096-slot reverse index with a 32-probe bound, exact `addresses[id]` confirmation, a linear fallback on probe exhaustion and bitmap duplicate detection. Copy/sync cost measurement remains open. This is not a claim that all P0 items are complete.

## Goals and priorities

| Priority | Workstream | Intended outcome | Status |
|---|---|---|---|
| P0 | Runtime wake locking | No wake polling in MMIO hook/cleanup lock; target idle sleep hard-disabled until lock-free wake exists | Safe fallback implemented; async sleep/wake not implemented |
| P0 | Runtime fault recovery | Classify drop/retry/rebuild; protect DMA ownership; reserve RX buffers | Implemented (2026-12-31): reserve pool, explicit fault table with fatal default, verified packet-level drops, bounded App-triggered rebuild policy |
| P0 | Stack protection | Validate kernel support and enable canaries if supported; harden parsers | Enabled by default (2026-12-31, `STACK_PROTECTOR ?= 1`): load-verified on one machine (Darwin 24.6.0), symbols resolve, no canary fault; minimum-kernel export is source-level evidence only |
| P1 | CE1 receive pool | Multi-buffer DMA pool and batched repost | Implemented (2026-12-31): 64-buffer independent pool, batched repost, lifecycle + counters; CE2 review keeps the single reusable buffer; the 64-vs-128 comparison still needs hardware measurements |
| P1 | TX MMIO | Reduce hot-path register snapshots/readbacks safely | Implemented (2026-12-31): per-packet CE4 hot path reduced to two index reads, full snapshot on a bounded 64-packet cadence, doorbell readback retained; MMIO counters added (debug only) |
| P1 | TX window | Raise software slot window, test 128 then 256 | Implemented 128 as the default (16/32/64 remain regression configs); 256 is configurable for evaluation only, throughput still needs hardware measurement |
| P1 | Runtime fairness | Time-bounded RX/TX/WMI service and lost-wakeup protection | Implemented (2026-12-31): 3 ms default pass budget (`ATH10K_RUNTIME_SERVICE_BUDGET_US`), weighted class slices, per-class quotas, post-unmask cause recheck and 1 ms continuation; mixed-load p99 still needs hardware measurement |
| P1 | RX efficiency | Compact reorder storage, faster DMA-address lookup, measured copy/sync reduction | Reorder memory implemented (2026-12-31): compact variable-length entries billed by actual payload, global 1 MiB cap plus a 256 KiB per-BA-session fairness quota, unified `RXFrames` delivery view. DMA-address lookup implemented (2026-12-31): arithmetic mapping ruled out (buffers migrate to independent mappings), replaced by a 4096-slot reverse index with a 32-probe bound, exact `addresses[id]` confirmation and a linear fallback, plus bitmap duplicate detection; copy/sync measurement still open |
| P2 | HT/VHT negotiation | Advertise only verified QCA9377 capabilities and correct peer intersection | Not started |

Recommended order: resolve P0 wake and error-lifecycle contracts first; then CE1 pool and TX changes; then scheduling and RX efficiency; finally PHY capability tuning. Validate stack-protector feasibility in parallel, but enable it only after target KEXT link/load checks.

## P0-A — Wake polling must not hold an interrupt-disabled lock

**Finding:** `src/runtime/Ath10kRuntime.cpp` `runtimeMMIOBegin()` acquires `_runtimeWakeLock` with local interrupts disabled and calls `RuntimePowerState::wake()` while holding it. `src/kext/Ath10kRuntimePower.hpp` sets `kRuntimeWakeTimeoutUs = 30000`; the interrupt-context budget is 200 us. `wake()` polls RTC state and delays between polls. The 30-ms delay occurs only when waking is needed, not on every MMIO access. The 200-us interrupt path is bounded but is not no-wait.

**Risk:** long local-interrupt masking, lock contention, latency spikes and watchdog pressure. A panic is a possible system-level consequence to test, not proven by this source alone.

**Plan:** move SOC_WAKE/RTC polling to deferred WorkLoop context outside the short interrupt-disabled lock; introduce serialized AWAKE/WAKING/ASLEEP/FAILED states and a single wake owner; return Deferred to concurrent MMIO requests while WAKING; retry them after wake completion. Preserve the invariant that non-wake MMIO cannot run until wake is confirmed and sleep cannot race an active wake/MMIO lease. Keep ISR/filter paths bounded and nonblocking. Drain/cancel deferred work during teardown.

**Tests:** `test_runtime_wake_lock_free.cpp`, `test_runtime_wake_race.cpp`, `test_runtime_wake_timeout.cpp`, IRQ/timer interleave, sleep/wake and teardown stress. Measure maximum interrupt-disabled duration.

**Acceptance:** no RTC polling or `IODelay()` under the interrupt-disabled wake lock; no MMIO while asleep; no lost deferred request or wake/sleep race; bounded ISR execution.

## P0-B — Runtime error classification and RX refill resilience

**Finding:** runtime HTT/RX refill errors can propagate to the worker and end the entire runtime. `htt-refill-allocation` is returned from the runtime refill path in `src/kext/Ath10kPCIDevice.cpp` (audited near line 3128). Initial RX pool allocation has bounded retries, but runtime refill allocation/sync/index failures do not all have a safe local recovery policy.

**Plan:** classify errors into (1) drop-and-continue for an individual malformed frame only when descriptor state and DMA ownership remain provably valid; (2) deferred bounded retry for temporary allocation pressure or transient CE/MMIO uncertainty while ownership remains retained; (3) controlled subsystem/runtime rebuild for ring corruption, firmware crash, invalid DMA mapping, duplicate/unknown buffer identity or uncertain ownership. Add a preallocated RX refill reserve to avoid packet-critical-path allocations. On reserve exhaustion, apply bounded backpressure/drop and schedule refill; never reuse a device-owned buffer. Audit all `htt-*` and `runtime-*` return paths and callers. Preserve DMA sync direction, descriptor ordering, ring indices and quarantine. Add counters for each reason, retry age, reserve occupancy, drops and escalation.

**Tests:** `test_rx_refill_allocation_retry.cpp`, `test_rx_refill_reserve_pool.cpp`, `test_htt_malformed_frame_recovery.cpp`, `test_runtime_fault_classification.cpp`, DMA quarantine and firmware-crash recovery tests.

**Acceptance:** transient pressure does not unnecessarily stop runtime; malformed frames are isolated only when safe; uncertain ownership fails closed into controlled recovery; no double-free, premature reuse or descriptor leak.

**Implementation status (2026-12-31):** the three-way classification lives in `src/kext/Ath10kConnection.hpp` as one `RuntimeFaultEntry` table (`deferred-retry` / `association` / `fatal`, unregistered reasons default to `fatal`). RX refill uses the preallocated reserve in `src/runtime/Ath10kRXReserveRuntime.hpp`, malformed packet-local frames were verified to drop through `rxBatchDrop` instead of stopping the runtime, and `src/kext/Ath10kRecoveryPolicy.hpp` bounds the App-triggered rebuild (3 consecutive attempts, 20 s cooldown, 60 s stability window before the budget returns). The driver still does not start a rebuild on its own.

## P0-C — Stack protector and untrusted-input hardening

**Finding:** `Makefile` globally places `-fno-stack-check -fno-stack-protector` in `KFLAGS`. The driver parses untrusted firmware and wireless data, including WMI/HTT/TLV/RX metadata, peer and aggregation fields.

**Plan:** validate Apple Clang, target kernel and KEXT runtime support for `-fstack-protector-strong` or strongest supported equivalent. Inspect generated objects for canary instrumentation and ensure runtime symbols resolve. If supported, remove the global disable and enable protection consistently for eligible KEXT code. If unsupported, document the exact limitation and retain explicit parser bounds checks; do not ship unresolved canary symbols. Evaluate `-fno-stack-check` separately; it is not the same as disabling canaries. Expand tests for truncated/oversized/nested/inconsistent TLVs, integer overflow, offset arithmetic and fixed-size stack arrays.

**Tests:** `test_stack_protector_build.sh`, KEXT symbol/link/load check, parser boundary tests and malformed-input fuzz corpus.

**Acceptance:** target KEXT builds and links with canary symbols resolved, loads successfully, and hostile-input tests pass; unsupported protection is documented with compensating controls.

**Status 2026-12-31 (default-on):** `STACK_PROTECTOR ?= 1` is now the shipping default (`STACK_PROTECTOR=0` is the documented opt-out and keeps the strict symbol gate). The build host has Xcode 26.3; `/System/Library/Kernels/kernel` exports `___stack_chk_fail` and `___stack_chk_guard`. The protected KEXT has 140 canary branches and passes `check-kext-symbols.py --allow-kernel-canary`. That KEXT (UUID `88854788-E5C0-3148-A001-4B0346386621`) was injected via OpenCore and loaded successfully on Darwin 24.6.0: `kmutil showloaded` reports the same UUID, the driver reached normal operation, and no `stack_chk` fault appeared. The minimum-kernel export is supported by source-level evidence only (`xnu-7195.141.2` `libkern/stack_protector.c` defines both symbols; no macOS 11 binary was inspected here, so `xcrun nm -m /System/Library/Kernels/kernel | grep stack_chk` on Big Sur is still required for binary proof). Hostile-input corpus: `tests/test_hostile_input.cpp` runs under ASan/UBSan from `scripts/run-tests.sh`. `-fno-stack-check` is evaluated and stays: Apple clang forwards `-fstack-check` to cc1 by default, and frames at the 4 KiB budget would then import `___chkstk_darwin`/`____chkstk_darwin`, which the symbol gate rejects.

## P1-A — CE1 multi-buffer RX pool and batched repost

**Finding:** CE1 has a 512-entry destination ring but runtime receive uses one reusable `_htcReadyBuffer` / runtime RX buffer slot and reposts it. Repost work includes DMA/descriptor synchronization and doorbell activity. CE2 also uses a reusable WMI receive buffer and needs a separate review. The 1-ms deferred reschedule tick is not evidence that every packet waits 1 ms; measure IRQ and deferred latency independently.

**Plan:** introduce independently tracked DMA buffers (initial experiment 64, compare 128); use producer/consumer indices and batch descriptor replenishment/doorbells where ordering permits. Review CE2 separately. Integrate every buffer with stop/reset, firmware crash, sleep/wake, DMA quarantine and restart. Preserve strict ownership transitions.

**Status (2026-12-31):** implemented as `Ath10k::CERxPool` (`src/kext/Ath10kCERxPool.hpp`) plus device glue. `kCE1RxPoolSize = 64` (power of two, divides the 512-entry ring) is armed in `prepareWMIRuntime()`; descriptor ordinal 0 stays the already-posted boot READY buffer, so no device-owned descriptor is ever rewritten. Completion advances only consumer indices; refills write descriptors in ascending slot order, flush the ring once, then issue a single `dst_write_index` doorbell with readback (Linux ath10k CE wmptr semantics). Flushes happen at `kCE1RxRepostBatch = 16` completions or at the end of each drain. Any slot/owner mismatch is fail-closed (`runtime-rx-descriptor`, `runtime-ce1-pool-ownership`, `runtime-ce1-repost`). Pool state dies in `endWMIRuntime()`/`startRuntimeCEIRQ()`/`clearTargetProbeState()`; buffers are released only when `releaseDMA && !_dmaQuarantine`, so quarantine keeps mappings alive. CE2 audit decision: keep the single reusable WMI buffer — WMI event rates are low and each event is parsed and reposted synchronously inside the same drain, so 63 extra 2 KiB mappings buy nothing measurable. Counters are published as `Ath10kCE1RxPool*` diagnostics. The 128-buffer comparison requires hardware throughput/p99 data and is not claimed here.

**Tests:** `test_ce1_rx_pool.cpp`, `test_ce1_ring_wrap.cpp`, `test_ce1_batch_repost.cpp`, `test_ce1_quarantine.cpp`, CE2 repost and teardown/restart tests.

**Acceptance:** no descriptor points to a free/CPU-owned buffer; no duplicate repost; no restart leaks; throughput and p99 latency improve without extra drops.

## P1-B — Reduce TX hot-path MMIO

**Finding:** `submitDataPacket()` calls `readCESnapshot()` for CE4; the audited helper reads 14 registers, then the path writes the doorbell and reads it back. `serviceDataTX()` also snapshots CE state, but is a service cycle and is not necessarily a second snapshot per packet.

**Plan:** identify minimum hardware state required per packet; cache software producer state and read only necessary consumer/index state. Move broad snapshots/diagnostics to bounded service cadence. Remove per-packet doorbell readback only after validating PCIe/MMIO ordering and posted-write completion semantics. Preserve typed MMIO outcomes, Deferred handling, rollback for definitely rejected writes and reconciliation for ambiguous/stale readback. Measure real MMIO latency; do not assume 1 us/read.

**Status (2026-12-31):** `submitDataPacket()` now reads only the CE4 `src_write_index` (producer) and `current_src_read` (consumer) on the fast path — two registers instead of the 14-register `readCESnapshot()`. The full snapshot (with `validateBMIPipeStructure`) runs once per `kDataTXStructCheckInterval` (64) packets, so a hardware reset/reprogram is still caught within one bounded window; `serviceDataTX()` keeps its full snapshot per service cycle and remains the primary structural validator. The producer/consumer values drive the same idle/full checks (`data-tx-ce-not-idle`, `data-tx-ce-producer`) that previously consumed the snapshot fields. The per-packet doorbell readback is retained until PCIe/MMIO ordering and posted-write completion are proven, so ambiguous-write reconciliation is unchanged. Deferred writes still roll back the slot, write index and high-water mark, and the watchdog semantics are untouched. Hot-path MMIO detail is exposed as `Ath10kPerfDataTxSubmits`, `Ath10kPerfDataTxIndexReads`, `Ath10kPerfDataTxSnapshotReads`, `Ath10kPerfDataTxDoorbellWrites`, `Ath10kPerfDataTxDoorbellReads` and `Ath10kDataTxStructChecks` (perf counters are compiled out in release). Remaining: measure real MMIO latency/CPU on hardware and decide whether the doorbell readback can be dropped.

**Tests:** `test_board_flow.cpp`, `test_connection.cpp`, `test_tx_watchdog.cpp`, `test_dma_policy.cpp`, `test_tx_mmio_fastpath.cpp`.

**Acceptance:** fewer MMIO operations and lower CPU cost without lost doorbells, duplicate submissions, premature slot release or watchdog regressions.

## P1-C — Increase TX software slot window safely

**Finding:** `ATH10K_DATA_TX_SLOTS` was constrained to 16/32/64 by a single `static_assert`. CE4 source ring has 8192 entries and the HTT TX ID/MSDU descriptor count is configured as 1056 in the WMI TLV INIT (`cfg[28]`), so the software slot pool was the immediate window constraint, not the CE ring size. Slot bookkeeping is already capacity-agnostic: linear slot allocation, mask-based CE index advance, `dataPending >= kDataTxSlots` admission, `dataHigh` and the watchdog scan. A single HTT data completion is bounded twice by the protocol: the HTC data pipe message limit is 256 bytes (12-byte header + 2 bytes/ID → 122 IDs) and the ID count field itself is one byte.

**Status (2026-12-31):** `TX_SLOTS` now defaults to 128 and the header fallback default matches it. The assertion was widened to "power of two in 16..256" and a second assertion keeps the window below the 1056-ID HTT namespace (1024 as a conservative bound), so the `txId` rotation always finds a free ID in a bounded number of steps. 16/32/64 remain regression configurations; 256 compiles and passes the window tests but is not the default and is not yet justified by measurements. The completion parser now promotes the ID count to `UInt32` before comparing it with `kDataTxSlots`, which keeps the check meaningful for windows ≥255 without changing behavior. `tests/test_tx_window.cpp` covers the full window at 128 and 256: admission/backpressure, CE4 and ID namespace wraparound, out-of-order and split completions, independent CE/HTT release conditions, late/duplicate ID rejection, the full-window watchdog and teardown that must not fake completion. The full-window flow in `test_connection.cpp` now splits completions by the 256-byte HTC message limit. DMA memory stays bounded at 128 × (2048 + 256 + 16) ≈ 290 KiB for the default window. Remaining: measure the window benefit (completion latency, frame sizes, airtime conditions) on target hardware and decide whether 256 should ever become the default.

**Plan:** implement/measure 128 first and evaluate 256 separately. Update slot arrays, backing buffers, static assertions, ID allocation/collision handling, completion parsing, admission/backpressure, queue wakeups, watchdog, teardown and DMA quarantine together. Validate wraparound and delayed/out-of-order completions. Treat slot count as a window influenced by completion latency and traffic, not a direct bandwidth cap.

**Tests:** `test_connection.cpp` (16/32/128), `test_tx_watchdog.cpp`, `test_board_flow.cpp`, `test_tx_window.cpp` (compiled for both 128 and 256).

**Acceptance:** higher sustained throughput at target load, bounded memory, no ID collision, stale completion acceptance, slot leak or teardown race.

## P1-D — Runtime scheduling fairness

**Finding:** IRQ/timer processing shares a WorkLoop; RX draining used `kHTTRxBudget = 64`. A fixed packet budget cannot bound service duration when packet/service costs vary, and it gives RX no fair share relative to WMI or TX completion.

**Status (2026-12-31): implemented.**
- `src/kext/Ath10kRuntimeScheduler.hpp` defines a bounded `RuntimeServicePass`: total budget `ATH10K_RUNTIME_SERVICE_BUDGET_US` (default 3000, compile-time checked to 500..20000) and cumulative class deadlines (WMI 25%, RX 75%, TX 100%, weights 1:2:1). Per-class item quotas are 32 WMI messages, 64 RX MPDUs (statically tied to `kHTTRxBudget`), and 256 TX completion slots (statically checked to cover the whole software window so a full-window completion still drains in one pass).
- `drainWMIRuntime()`, `serviceHTTRx()` and `serviceDataTX()` take one absolute deadline before entering their loop and then only compare timestamps; exhausting quota or the class slice sets `remaining`/`truncated` and returns, leaving the rest to a 1 ms continuation. A truncated TX scan does not advance `dataRead`, otherwise CE-consumed slots skipped by the scan would never be marked `ceConsumed` and would raise a false 5 s timeout.
- Lost wakeup: both the IRQ action and the timer recheck the CE wrapper cause once after a verified unmask. Remaining work becomes a single 1 ms continuation instead of an unbounded `while (pending)` loop; `_service.truncated` also counts as pending at handoff.
- Observability: `RuntimeServiceStats` records per-pass duration (last/max), per-class served counts (last/max), truncations per class, reschedules and longest starvation; published as `Ath10kRuntimeService*` properties only under `ATH10K_DIAGNOSTICS`.
- Unchanged: RX quota stays 64 (the budget was not simply raised), service order stays WMI → RX → TX, and the existing fault deferral/quarantine semantics are untouched.

**Tests:** `tests/test_runtime_budget_fairness.cpp` (weighted slices, quotas, truncation and starvation stats), `tests/test_runtime_irq.cpp` (lost-wakeup recheck after unmask), `tests/test_runtime_irq_timer_interleave.py` (mask → service → unmask → recheck ordering and budget checks in all three loops), `tests/test_rx_pipeline.cpp`, `tests/test_wmi_runtime.cpp`, `tests/test_connection.cpp`, `tests/test_tx_window.cpp`.

**Acceptance:** bounded service duration and no starvation/lost work are verified on the host; stable p99 latency under mixed RX/TX/WMI load still requires hardware measurement.

## P1-E — RX copy, reorder memory and DMA-address lookup

**Findings:** RX pool uses 1023 buffers in 64-KiB DMA chunks, not one contiguous 2-MiB allocation. RX service tracks per-chunk sync with `poolSynced`; whole-chunk sync per MPDU is not established. The audit did not establish a fixed three-copy-per-frame path or volatile byte wipe; do not treat those as facts. Reorder used to copy a fixed-size `RXBatch` (~16.6 KB) into `IOMalloc(sizeof(RXBatch))`; the global 1-MiB budget was therefore a held-batch cap of 62, and one session could consume the whole budget. `Ath10kRxSetup.hpp` linearly searches up to 1023 buffers for returned DMA addresses, potentially repeated for many addresses per message.

**Implemented reorder storage (2026-12-31):**
- `src/kext/Ath10kRX.hpp` adds `RXReorderEntry` (300-byte descriptor, 24-byte native header, metadata, `offsets[count]`, `lengths[count]`, `data[used]`), `rxReorderEntryBytes(count, used)` for the real allocation size, and `rxReorderPack()` which copies only the actual payload and the populated subframe table. Each entry records `allocBytes`, and wipe/release use that exact length (`destroy(entry, bytes)`), so the variable extent is fully wiped before it is freed.
- Delivery is unified through a borrowed `RXFrames` view: `releaseRXBatch(RXBatch&)` became `releaseRXFrames(const RXFrames&)`, built by `rxBatchFrames()` for immediate release and by `RXReorder::framesOf()` for queued release. `acceptSecureRX`/PN/`rxKeyEpoch`/EAPOL ordering is unchanged.
- Budgets: the global cap stays `kReorderBudgetBytes = 1 MiB` but is now charged by `allocBytes`; `kReorderSessionBudgetBytes = kReorderBudgetBytes / 4` (256 KiB) adds a per-BA-session fairness quota so at least four sessions can make progress and no single session can own the budget. Exceeding either bound drops only the current frame (`Allocation`). Compile-time assertions keep the session quota below the global cap and large enough for several full-size batches.
- Semantics unchanged: sequence-window advance, duplicates, late frames (>=2048), the 100-ms hole timeout, DELBA in-order drain, peer/generation invalidation and `discardForKeyChange` all keep their previous behavior; only the entry type and accounting changed.
- Observability: `heldBytes`, `peakHeldBytes`, `copiedBytes`, `maxHoldMs` and `sessionOverflow` join the existing `held/queued/released/duplicates/late/timeouts/holes/overflow` counters and are published as `Ath10kRxReorder*` properties.
- Host-side facts: a small entry is roughly 1/40 of a fixed `RXBatch`, and the copy per queued MPDU drops from `sizeof(RXBatch)` to the actual `used` bytes. Real hardware peak memory, copy time and drop-reason distribution still require measurement.

**Implemented DMA-address lookup (2026-12-31):**
- Arithmetic mapping is ruled out and the reason is recorded in the source: the `chunkBase + offset*2 KiB` layout only holds while a buffer is still in its original pool. The first explicit completion moves each buffer to its own `_httRecycled[id]` DMA buffer, after which the address has no arithmetic relation to a chunk base.
- `RxSetupState::addressIndex[kRxAddressSlots = 4096]` (8 KiB, `id + 1` per slot, 0 = empty) is maintained by `rxAddressIndexClear/Insert/Rebuild`. `rxAddressHash()` drops the 11 alignment bits and mixes with a multiplicative hash. Inserts never delete physically: a hit is confirmed against `addresses[id]` and probing continues on mismatch, so stale mappings are harmless. The table is rebuilt from `addresses[]` whenever `addressIndexUsed` reaches `kRxAddressLoadLimit` (50%), which keeps probe chains short.
- `rxBufferIdForAddress()` probes at most `kRxAddressProbeLimit = 32` slots. If the limit is exhausted it falls back to the exact linear scan and counts `paddrAddressLookupFallbacks`; a valid address is therefore never rejected, and the worst case degrades to the previous cost instead of gaining a new failure mode. An empty slot is a definitive miss because entries are never removed.
- Duplicate detection inside one indication changed from an O(n²) scan over up to 256 ids to a `kHTTRxPosted` bit map (`addressSeen[128]`), so duplicate checks are O(1) per address.
- Only two production sites write `addresses[]` (initial ring fill and the refill commit); both update the index and `tests/test_rx_address_index_contract.py` fails the build if a future write misses the insert.
- Observability: `paddrAddressLookups`, `paddrAddressLookupSteps`, `paddrAddressLookupWorst`, `paddrAddressLookupMisses`, `paddrAddressLookupFallbacks`, `addressIndexRebuilds` and `addressIndexUsed` are published as `Ath10kHTTRxAddress*` properties (diagnostic builds). Memory cost is a fixed 8 KiB with no dynamic allocation.
- Host-side facts: a normal hit needs 1–3 probes, the hard bound is 32 per address, and a 256-address indication now costs at most 8192 probes instead of up to ~262k address comparisons. Real hardware share of lookup time still requires measurement.

**Plan (remaining):** profile actual copies, syncs and allocations on hardware. Preserve duplicate/stale/invalid address checks, restart generation and DMA quarantine. Keep global memory bounded.

**Tests:** `test_rx_pipeline.cpp`, `test_rx_refill.cpp`, `test_rx_reorder_delivery_contract.py` (container bounds, compact billing, view semantics, wipe contract), `test_rx_compact_reorder.cpp` (compact storage, geometry fail-closed, ordering/duplicate/late/timeout/DELBA), `test_rx_memory_budget.cpp` (global bound, per-session fairness, allocation drop accounting, full release on drain/reset), `test_rx_address_lookup.cpp` (initial pool, post-migration addresses, unknown/unaligned/stale rejection, index rebuild, 256-address parser integration and probe bound), `test_rx_address_index_contract.py` (index maintenance points, bounded lookup, arithmetic mapping rejection), `test_network_rx.cpp`, `test_connection.cpp`, `test_rx_secret_lifecycle.py`.

**Acceptance:** lower measured CPU/copy cost, bounded reorder memory, unchanged ordering/BA semantics and safe rejection of invalid/stale addresses. The bounded-memory, unchanged-semantics and bounded-lookup parts are covered by host tests; measured CPU/copy cost still needs hardware data.

## P2-A — HT/VHT capability correctness

**Finding:** local VHT capability construction is conservative and omits some beamforming/STBC claims; MPDU/A-MPDU limits are constrained. Local capability, peer advertisement and negotiated intersection must not be conflated.

**Plan:** verify QCA9377 silicon/firmware support for RX/TX LDPC, RX/TX STBC, SU beamformer/beamformee, max MPDU and A-MPDU exponent. Advertise only local support; negotiate direction-specific local/peer intersection. Never fabricate or rewrite AP-advertised capabilities. Confirm RX buffers/parser limits before increasing MPDU maximum. Treat A-MPDU exponent as a maximum capability, not a promise of aggregate size.

**Tests:** `test_capability_limits.cpp`, `test_connection.cpp`, `test_rx_rate.cpp`, HT/VHT intersection and QCA9377 LDPC/STBC tests.

**Acceptance:** valid negotiation across APs, no oversized-frame overrun, and measured PHY throughput improvement without stability regression.

## Cross-cutting validation and release gates

- Record baseline/candidate throughput, p50/p95/p99 latency, loss, CPU, MMIO operations/packet, DMA allocation failures, recovery count and maximum interrupt-disabled duration.
- Run focused C++ tests under ASan/UBSan where host-testable, Python regressions, static checks, KEXT build and symbol checks.
- On target Intel Mac, test KEXT load/unload, repeated sleep/wake, reconnect, firmware restart, bidirectional load and long soak.
- Exercise DMA quarantine and teardown for every pool/window configuration.
- Keep each workstream in a separate patch/commit with rollback; host tests cannot establish RF throughput or PCIe timing.

## Decisions still open before implementation

- CE1 pool: start with 64; compare 128 after correctness and baseline measurements.
- TX window: the source default is now 128; raising it to 256 requires measured completion latency, memory and throughput data first.
- RX reorder budgets: global `kReorderBudgetBytes = 1 MiB` and per-session `kReorderSessionBudgetBytes = kReorderBudgetBytes / 4 = 256 KiB` are compile-time constants billed by each entry's `allocBytes`; changing either requires keeping the `static_assert`s (session quota below the global cap, large enough for several full-size batches).
- RX address index: `kRxAddressSlots = 4096` (8 KiB fixed memory), `kRxAddressProbeLimit = 32` and `kRxAddressLoadLimit = 2048` are compile-time constants. Shrinking the table above 1023 posted buffers breaks the 50% load ceiling and forces frequent rebuilds; raising the probe limit only increases the worst-case comparison count. Both `static_assert`s must keep holding.
- Delivery: focused patch preserving original source, or complete updated source package.

**Per-workstream status in this document covers only the committed changes and host tests it names. Real RF throughput, airtime behavior and PCIe/MMIO timing still require target-hardware measurements, and planned test names are not evidence that a test exists or passes.**
