# R09-A — Network hot-path performance audit

Date: 2026-12-27
Scope: static review of RX/TX hot paths, interrupt and timer wakeups, MMIO access,
DMA synchronization, and diagnostics in the production Kext C++.
Production behavior changed: none. This document records audit findings only.

## 1. Executive summary

Several code paths add measurable per-packet or per-message overhead on the
network data path. The largest contributors are:

1. RX: byte-by-byte `volatile` wiping in `AthSecurity::wipe()`, invoked
   unconditionally multiple times per MPDU (defrag transaction begin/commit and
   `RXBatch::wipe()`).
2. TX: per-packet full CE snapshot (14 MMIO reads), doorbell readback, and
   multiple DMA syncs inside `submitDataPacket()`, executed under the shared
   work-loop gate.
3. CE1/CE2 control receive: full CE snapshot (14 MMIO reads), 2 KB `bzero`,
   buffer/ring sync, and doorbell readback for every firmware message, including
   HTT TX completion indications.
4. RX: per-MPDU zeroing of ~5.5 KB scratch/state, per-buffer 2 KB zeroing, and
   3–4 full-frame copies per delivered packet.
5. IRQ/timer: duplicated device masking per interrupt, and a deferral path that
   keeps the IRQ masked and falls back to 1 ms polling while `pendingMPDUs` is
   non-zero, bounding progress to `kHTTRxBudget` (64) MPDUs per poll.

These are static observations. No runtime profiling was performed in this
environment; the percentages/limits below are estimates for prioritization.

## 2. Baseline context verified in code

- Runtime IRQ is enabled by default: `RUNTIME_IRQ ?= 1` (`Makefile:41`),
  `ATH10K_RUNTIME_IRQ 1` (`src/kext/Ath10kPerformance.hpp:5-7`).
- Poll interval rule (`src/kext/Ath10kPCIDevice.cpp:1376`):
  `asleep ? 100 : (pending ? 1 : (Connected && !IRQArmed ? 1 : 10))`.
  The 10 ms value is a fallback timer when IRQ is armed, not the polling-mode
  interval; connected polling mode uses 1 ms.
- CE4 (HTT TX H2T) remains polling-only; CE1–CE3 are interrupt-driven
  (`src/runtime/Ath10kRuntime.cpp:379-380`).
- RX batch delivery is enabled by default: `RX_BATCH ?= 1` (`Makefile:42`),
  `ATH10K_RX_BATCH 1` (`src/kext/Ath10kPerformance.hpp:8-10`), with a 64-packet
  delivery batch limit (`Ath10kPerformance.hpp:16`). Batching is enabled only
  inside each `serviceRuntime()` pass (`Ath10kPCIDevice.cpp:1228,1285`).
- TX output queue capacity is 256 (`Ath10kNetwork.cpp:30`), but the in-flight
  window is `kDataTxSlots = 64` (`Makefile:33`, `Ath10kConnection.hpp:76-77`).
  The output queue resumes when `dataPending <= 48`
  (`Ath10kNetwork.cpp:2159`).
- `IOGatedOutputQueue` targets the same work loop used by runtime actions
  (`Ath10kNetwork.cpp:30`), so `outputPacket()` and runtime servicing serialize.
- Debug logging is compiled out by default via `DEBUG_LOG ?= 0` (`Makefile:37`),
  although `Ath10kDebug.hpp:11-15` defaults the macro to 1 when the Makefile
  flag is not passed.

## 3. Findings

### P0-1 — Per-MPDU byte-wise volatile wiping on the RX path

`AthSecurity::wipe()` is a byte-by-byte `volatile` loop
(`src/shared/Ath10kSecurity.hpp:5-10`). It cannot be vectorized and costs roughly
1–2 cycles per byte. It is called on every RX MPDU regardless of whether
fragmentation or reordering is active:

- `serviceHTTRxOne()` calls `_rxDefrag.beginTransaction()`
  (`Ath10kPCIDevice.cpp:3024`) and `_rxDefrag.commitTransaction()`
  (`Ath10kPCIDevice.cpp:3144`) for every MPDU. Both paths call
  `clearEntry(pendingEntry)` (`Ath10kRX.hpp:100-102,120-150`), each wiping the
  ~2.3 KB `Entry` (2048-byte payload buffer plus metadata). That is ~4.7 KB of
  volatile byte writes per MPDU even with no fragments.
- `_rxBatch.wipe()` runs after every MPDU (`Ath10kPCIDevice.cpp:3173`,
  implementation `Ath10kRX.hpp:37-48`). It wipes `used` payload bytes plus the
  300-byte descriptor, 384-byte offsets, 384-byte lengths, and 24-byte native
  header: ~1.9 KB minimum and ~3.4 KB for a 1500-byte frame.
- Chained/fragmented MPDUs also wipe `_rxAssembly`
  (`Ath10kPCIDevice.cpp:3043,3175`).
- Host-side reorder (`rxMode == 1`, `firmwareReorder == false`) wipes the whole
  `sizeof(RXBatch)` (~17 KB) per held batch in `RXReorder::step()`
  (`Ath10kRX.hpp:489,596`).

A normal 1500-byte RX MPDU therefore performs ~8 KB of volatile byte stores in
wiping alone. At 80k pps this is ~640M volatile byte iterations per second,
before zeroing and copying.

Suggested direction: use `memset_s`/`bzero` for non-secret data; make
`RXDefrag` wipe conditional on `pendingEntryValid`/fragment activity instead of
every transaction; wipe only the used entries of `RXBatch` metadata and avoid
wiping non-secret payload in the hot path.

### P0-2 — Per-TX-packet CE snapshot, doorbell readback, and DMA syncs

Every data packet enters `submitDataPacket()`
(`src/network/ethernet/Ath10kNetwork.cpp:2057-2143`):

- `readCESnapshot(_regs, 4, snap)` (`Ath10kNetwork.cpp:2080`) performs 14 MMIO
  reads (`src/kext/Ath10kCE.hpp:124-153`), including static configuration
  registers (`srcBase`, `srcSize`, `ctrl1`, IE masks, watermarks). All reads use
  `ok &=`, so none short-circuit.
- Ring sync (`Ath10kNetwork.cpp:2089`), payload/fragment/command syncs
  (`Ath10kNetwork.cpp:2101`), ring sync (`Ath10kNetwork.cpp:2109`), and
  `OSSynchronizeIO()` (`Ath10kNetwork.cpp:2128`).
- Doorbell write followed by an immediate MMIO readback
  (`Ath10kNetwork.cpp:2131,2140`).
- `txId` allocation scans up to 64 slots per packet
  (`Ath10kNetwork.cpp:2096-2098`).

Every MMIO access goes through `runtimeMMIOBegin/End`
(`src/runtime/Ath10kRuntime.cpp:41-95`), which acquires `_runtimeWakeLock` with
interrupts disabled and calls `RuntimePowerState::wake()` per access. Each
`read32Direct` issues `OSSynchronizeIO()` before and after the read
(`src/kext/Ath10kRegisterIO.hpp:63-71`). A TX packet therefore performs roughly
16 MMIO operations, ~16 lock/unlock cycles, and ~30 memory barriers.

Because `outputPacket()` runs under the same work-loop gate as RX and interrupt
servicing, this per-packet TX cost also delays RX processing.

Completion path: `serviceDataTX()` performs another 14-read CE snapshot at
`Ath10kNetwork.cpp:2195` each time it runs with `dataPending` non-zero. The
function is called twice per worker pass (via `serviceConnection()` at
`Ath10kNetwork.cpp:954` and directly at `Ath10kPCIDevice.cpp:1262`), so a TX
worker pass can perform up to 28 snapshot reads on top of the per-packet
submission cost. There is no doorbell batching: each `submitDataPacket()` call
writes the CE4 doorbell for exactly one packet.

Doorbell readback semantics: the comment at `Ath10kNetwork.cpp:2123-2127`
explains that the access hook can reject a write before it reaches the device.
Only `writeResult != Granted` triggers rollback of `slot`/`dataPending`/
`dataWrite` (`Ath10kNetwork.cpp:2132-2138`, counted in
`dataDoorbellDeferred`). A readback mismatch does **not** roll back the packet:
it only increments `dataDoorbellUnconfirmed` and emits a rate-limited warning
(`Ath10kNetwork.cpp:2140-2144`); the packet remains owned and is resolved by
`serviceDataTX()` observation or timeout. The readback is therefore a
diagnostic/confirmation check today, not part of the state-machine rollback.
Before removing it, confirm its diagnostic value; debug-gating it or folding it
into a batched confirmation preserves the intent without a per-packet MMIO read.

Suggested direction: cache static CE configuration at setup and read only
`srcWriteIndex`/`currentSrcRead` on the hot path; validate the full pipe only on
error; make the doorbell readback debug-only or rely on write ordering; batch
register reads under one lock; batch multiple descriptors before a single
doorbell while preserving the `writeResult != Granted` rollback contract;
replace the 64-slot linear scan with a free-slot bitmap or free-list.

### P0-3 — Per-message CE1/CE2 repost cost

- `htcRepostRuntimeReceive()` (`Ath10kPCIDevice.cpp:1858-1923`) executes a
  14-read CE snapshot (`:1870`), destination ring sync (`:1879`), `bzero` of
  the 2 KB receive buffer (`:1899`), buffer and ring syncs (`:1902`), and a
  doorbell write plus readback (`:1911`) for every CE1 message. CE1 carries HTT
  TX completion indications, so this cost scales with TX traffic.
- `repostWMIBuffer()` (`Ath10kPCIDevice.cpp:2358-2403`) performs the same
  pattern for CE2: snapshot (`:2367`), ring sync (`:2372`), 2 KB `bzero`
  (`:2389`), syncs (`:2392`), doorbell write plus readback (`:2398`).
- `drainWMIRuntime()` (`Ath10kPCIDevice.cpp:3740-3889`) reads `FW_INDICATOR`
  on every call (`:3745`) and unconditionally syncs the CE1 and CE2 destination
  rings on each loop iteration before checking `nbytes` (`:3784`).

Suggested direction: reuse cached CE configuration and only read the indices
needed to validate the next slot; remove the unconditional 2 KB `bzero`; gate
doorbell readbacks behind a debug flag; read the destination write index before
syncing the ring, and avoid re-syncing rings with no new entries.

### P1-1 — Per-MPDU scratch zeroing, per-buffer zeroing, and lazy DMA allocation

- `serviceHTTRxOne()` clears the full `_rxServiceScratch` (~3.4 KB:
  `Ath10kPCIDevice.hpp:384-397`) and `_rxServiceData` (2048 bytes) for every
  MPDU (`Ath10kPCIDevice.cpp:2912,2921`), although a single MPDU typically uses
  only 1–4 entries.
- Each recycled RX buffer is zeroed with `bzero(..., 2048)`
  (`Ath10kPCIDevice.cpp:3106`) and synced (`:3107`); the ring and index are also
  synced and fenced per MPDU (`:3118-3128`).
- Buffers are allocated lazily inside the hot path on first use
  (`Ath10kPCIDevice.cpp:3096-3111`); after connection the first traffic can
  trigger up to 1023 2 KB DMA allocations in `serviceHTTRxOne()`.

Suggested direction: clear only the entries used by the current MPDU; remove
the per-buffer `bzero` unless required by firmware (initialize once at setup);
preallocate the recycled buffer pool during setup.

### P1-2 — Multiple full-frame copies on RX and TX

RX path per delivered frame:

1. Chained fragments are copied into `_rxAssembly`
   (`Ath10kPCIDevice.cpp:3069`).
2. Raw mode (`rxMode == 0`) copies the full frame into `_rxNormalized` via
   `normalizeRawRX()` (`Ath10kRX.hpp:345-372`, called at
   `Ath10kNetwork.cpp:697`).
3. `decodeEthernetRX()` writes the Ethernet frame to a 1514-byte stack buffer
   (`Ath10kRX.hpp:432-434`, decode at `Ath10kConnection.hpp:3377-3378`).
4. `appendRXBatch()` copies the stack frame into `RXBatch::data`
   (`Ath10kRX.hpp:454`).
5. `releaseRXBatch()` copies from `RXBatch::data` into the mbuf via
   `mbuf_copyback()` (`Ath10kNetwork.cpp:793`).

Native mode therefore performs at least three full-frame copies per packet;
raw mode and chained buffers add more.

The decode routines also contain source-level byte-by-byte copy loops:
`decodeEthernetRX()` mode 2 at `Ath10kConnection.hpp:3334-3335`, mode 1 at
`Ath10kConnection.hpp:3377-3378`, A-MSDU paths in `decodeAMSDUSubframe()` at
`Ath10kConnection.hpp:3248-3249,3262-3263`, and `appendRXBatch()` at
`Ath10kRX.hpp:454`. Because the default build uses `OPT ?= -O2`
(`Makefile:36`), Clang will usually recognize these as `memcpy`/vectorized
loops; the source form does not by itself prove byte-at-a-time machine code.
Replacing them with explicit `bcopy`/`memcpy` is low risk and worth doing for
guaranteed code generation, but the gain should be measured (disassembly or
profiling) rather than assumed to be the main bottleneck.

TX path per packet: `mbuf_copydata()` into a stack `data[1514]`
(`Ath10kNetwork.cpp:621`) followed by `bcopy()` into the DMA payload
(`Ath10kNetwork.cpp:2091`), plus `htcZero(f, 256)` and a 50-byte prefetch copy
in `buildHTTPacket()` (`Ath10kConnection.hpp:3193-3212`).

Suggested direction: decode directly into `RXBatch::data` (removing the stack
frame intermediate); write RX batch data directly into a contiguous mbuf
(avoid `mbuf_copyback()` chain traversal); copy TX mbuf data directly into the
DMA payload and validate in place, removing the stack intermediate.

### P1-3 — Interrupt/timer MMIO overhead and 1 ms polling fallback under load

- `runtimeIRQFilter()` masks the device through
  `maskRuntimeWorkerIRQLockedResult()` (`Ath10kRuntime.cpp:309`, ~5 MMIO
  accesses). `runtimeIRQAction()` masks again unconditionally
  (`Ath10kRuntime.cpp:427`), acknowledges CE1–CE3 (`:431-435`), reads the CE
  wrapper summary (`:451-452`), and unmasks (`:478`). One interrupt therefore
  performs roughly 12+ MMIO operations, each through the hook lock and fences.
- `wmiTimerFired()` (`Ath10kPCIDevice.cpp:1318-1379`) also masks, acknowledges,
  services, reads the summary, and unmasks every 10 ms while IRQ is armed.
- `serviceHTTRx()` processes at most `kHTTRxBudget = 64` MPDUs per call
  (`Ath10kRxSetup.hpp:16`, `Ath10kPCIDevice.cpp:2863`). If
  `pendingMPDUs`/CE repost state remains after one pass, both
  `runtimeIRQAction()` (`Ath10kRuntime.cpp:470-477`) and `wmiTimerFired()`
  (`Ath10kPCIDevice.cpp:1362-1376`) keep the IRQ masked and arm a 1 ms timer.
  Under sustained RX this can persist as masked-IRQ polling, capping progress at
  64 MPDUs per millisecond and paying full `serviceRuntime()` overhead each tick.

Suggested direction: avoid re-masking in the action when the filter already
masked; process multiple rounds or raise the per-pass budget before deferring;
ensure deferred work re-enables the interrupt path instead of remaining in
masked 1 ms polling.

### P1-4 — `serviceDataTX()` runs twice per worker pass

`serviceConnection()` calls `serviceDataTX()` at its start
(`Ath10kNetwork.cpp:954`), and `serviceRuntime()` calls it again at the end
(`Ath10kPCIDevice.cpp:1262`). With TX pending, each call performs another
14-read CE4 snapshot (`Ath10kNetwork.cpp:2195`) and validation.

Suggested direction: call it once per pass after parsing CE1 completions, or
make the second call a no-op when no new completions were observed.

### P2 — Secondary overheads

- **Idle RX pool sweep**: `sampleHTTRxPool()`
  (`Ath10kPCIDevice.cpp:3181-3225`) runs once per second when RX/TX counters
  did not change (`:1279-1280`). It syncs 16 pool chunks (`:3185-3186`) and up
  to 1023 recycled buffers (`:3198-3199`) and scans ~2 MB of memory, causing a
  periodic CPU/cache spike while idle or in light traffic.
- **Two `uptimeNS()` calls per RX packet**: `releaseRXBatch()` measures delivery
  time with `clock_get_uptime()` + `absolutetime_to_nanoseconds()` twice per
  packet (`Ath10kNetwork.cpp:799-801`, implementation
  `Ath10kRuntime.cpp:8-11`).
- **Regulatory recomputation per worker pass**: when connected,
  `serviceConnection()` calls `serviceRadioMaintenance()` every pass
  (`Ath10kNetwork.cpp:1078`), which reaches
  `stationOperationalPowerLimit()` (`Ath10kConnection.hpp:980`) and loops
  `countryPower()` (`Ath10kRegulatory.hpp:101-129`) over regulatory rules for up
  to four channels.
- **Host-side reorder clone**: `finishNetworkRX()` supplies a clone callback
  that does `IOMalloc(sizeof(RXBatch))` plus `bcopy`
  (`Ath10kNetwork.cpp:826-829`); `sizeof(RXBatch)` is ~17.5 KB including the
  16 KB `data` array (`Ath10kRX.hpp:28-36`). The clone is invoked only from
  `RXReorder::receive()` at `Ath10kRX.hpp:573`, and only when all of the
  following hold: firmware reorder is disabled, a BA session matches
  (`Ath10kRX.hpp:508-513`), the packet is not late/duplicate, `delta != 0`
  (out-of-order; in-order releases directly at `:557-561`), the slot is free,
  and `held < kReorderMaxHeld` (~62 batches, `:568-572`). When
  `firmwareReorder == true` or no BA session matches, batches are released
  directly at `:514-534` and no clone occurs. Staged batches later incur the
  ~17.5 KB volatile wipe noted in P0-1 (`Ath10kRX.hpp:489,596`). Existing
  properties `Ath10kRxReorderQueued/Held/Released/Overflow/Holes/Duplicates/
  Late/Timeouts` (`Ath10kNetwork.cpp:521-528`) can confirm whether this path is
  active; `Queued` increments once per clone.
- **Disconnect stall**: `wipeConnectionSecrets()` wipes the entire
  `ConnectionState` byte-by-byte (`Ath10kConnection.hpp:445`), including EAPOL
  buffers and TX slot state, causing a one-time stall on teardown.
- **Debug logging**: with `DEBUG_LOG=1` (or without the Makefile define),
  `ATH10K_LOG_RAW_AT` and rate-limited logging in per-message and per-batch paths
  add `IOLog` formatting cost. Default Makefile builds compile these out
  (`Makefile:37` sets `DEBUG_LOG ?= 0`; `Ath10kDebug.hpp:50,98-122` compiles
  the logging macros to nothing). A few data-path error logs are not
  rate-limited: `submit-failed` (`Ath10kNetwork.cpp:659`), `ce-overrun`
  (`:2206`), `completion-sync-timeout` (`:2213`), and `command-sync-timeout`
  (`:2240`). They do not currently storm per packet: `submit-failed` sets
  `stage = Failed` so subsequent packets exit at the entry check `:593`
  (rate-limited); the CE timeout/overrun errors are not in
  `runtimeStateErrorRetryable` (`Ath10kConnection.hpp:516-540`) and terminate
  the runtime via `endWMIRuntime()`, with `:2213`/`:2240` additionally gated by
  `oldestPendingAge() >= 5000` (`:2198,2211,2238`). Switching these four sites
  to `ATH10K_LOG_ERROR_RL` is still recommended for consistency. Some
  `ATH10K_LOG_RAW_AT(Error)` logs in `drainWMIRuntime()` (e.g.
  `Ath10kPCIDevice.cpp:3847`) are also unthrottled but are terminal error
  paths; high-frequency envelope/HTT logs are bounded by counters
  (`rawCount <= 64`, `messages <= 16`, etc.).
- **RX batch flush latency**: with batching enabled, queued packets are flushed
  at 64 packets or at the end of `serviceRuntime()` (`Ath10kNetwork.cpp:816`),
  so small bursts wait until the end of the worker pass.
- **RX reserve fallback and refill cadence**: constants are capacity 256, low
  water 128, refill budget 64 (`Ath10kPerformance.hpp:15`). Preparation primes
  up to 4×64 = 256 entries (`Ath10kRuntime.cpp:526-527`) and arms the timer for
  10 ms (`:528`). The reserve timer runs on its own `IOWorkLoop`
  (`Ath10kRXReserveRuntime.hpp:52-60`); each firing refills up to 64 entries
  and rearms after 1 ms when the count is below 128, otherwise after 10 ms
  (`:114-127`). While below low water the maximum refill rate is therefore
  ~64 mbufs/ms. A reserve miss does **not** drop the packet directly:
  `take()` increments misses and falls back to
  `delegate.allocateRXReservePacket(length)` (`:239-259`). A drop
  (`rxDrop(Allocation)`) only occurs if that direct allocation returns null or
  `mbuf_copyback()` fails (`Ath10kNetwork.cpp:792-797`). Published properties
  `Ath10kRxReserveEnabled/Available/Hits/Misses/Refills/Failures`
  (`Ath10kNetwork.cpp:562-567`) allow direct measurement; high `Misses` means
  hot-path fallback allocation, not packet loss.

## 4. Verified non-issues / clarifications

- The 256-entry output queue is not the primary throughput limiter; the 64-slot
  in-flight window and per-packet TX overhead bind first.
- RX batch delivery is enabled by default in the standard build
  (`RX_BATCH ?= 1`), not disabled unless overridden.
- The 10 ms poll interval is not the no-IRQ latency bound; connected polling
  mode polls at 1 ms, and armed-IRQ mode wakes immediately on interrupt.
- Target power save is off by default (`radio.requestedPS` defaults to false and
  is only enabled by the control `RadioOptions` command). If enabled, 60 ms of
  inactivity can enter target sleep and switch polling to 100 ms, which would
  add latency in light interactive traffic.
- `txAdmissionDropped` on TID exhaustion is WMM ACM admission denial, not a
  resource-exhaustion path.
- RX reserve exhaustion is not an immediate packet drop: `take()` falls back to
  direct mbuf allocation on a miss; only allocation or copy failure drops with
  `Allocation`. Use `Ath10kRxReserveMisses` for fallback frequency and
  `Ath10kRxReserveFailures`/allocation drops for real loss.
- The unthrottled data-path error logs only execute in `DEBUG_LOG=1` builds and
  the reviewed sites are bounded by state transitions or runtime teardown, not
  per packet.
- Source-level byte-copy loops in `decodeEthernetRX()`/`appendRXBatch()` are
  compiled with `-O2`; likely lowered to `memcpy`/vectorized code, so explicit
  `bcopy`/`memcpy` is a low-risk cleanup rather than a confirmed major cost.

## 5. Recommended order of work

1. Replace volatile byte-wise wiping on non-secret RX data with `memset_s`/
   `bzero`, and make `RXDefrag`/`RXBatch` wiping conditional and minimal.
2. Cache CE configuration, reduce per-packet/per-message CE snapshots to the
   necessary index reads, and make doorbell readbacks debug-only; consider
   batching descriptors before a single doorbell while preserving the
   `writeResult != Granted` rollback contract.
3. Reduce per-MPDU scratch zeroing, remove per-buffer 2 KB zeroing, and
   preallocate the RX recycled buffer pool.
4. Remove intermediate RX/TX copies (decode into `RXBatch::data`, write directly
   to mbuf, `mbuf_copydata` directly into DMA payload); replace explicit
   byte-copy loops with `bcopy`/`memcpy` as low-risk cleanup and verify with
   disassembly/profiling whether `-O2` had already optimized them.
5. Remove duplicate IRQ masking and fix the masked 1 ms polling fallback under
   sustained load; remove the duplicate `serviceDataTX()` call.
6. Move or rate-limit the idle RX pool sweep; remove per-packet `uptimeNS()`
   measurement from the delivery path; cache regulatory power computations.
7. Revisit host reorder clone/wipe behavior and `wipeConnectionSecrets()`
   teardown cost.

## 6. Validation plan

- Measure baseline and post-change throughput/latency with bidirectional
  traffic (e.g., iperf3 and ping under load), recording CPU usage and packet
  rate.
- Use existing counters/properties to attribute stalls:
  `Ath10kHTTRxBudgetHits`, `Ath10kRxDeliveryTotalNS`, `Ath10kDataTxStall*`,
  `Ath10kDataTxTransientRetries`, `Ath10kRuntimeWorkerMaxNS`, runtime IRQ
  counters, RX reserve counters (`Ath10kRxReserveAvailable/Hits/Misses/Refills/
  Failures`), and reorder counters (`Ath10kRxReorderQueued/Held/Released/
  Overflow/Holes/Duplicates/Late/Timeouts`).
- Note that data-path logging is compiled out with the default
  `DEBUG_LOG=0`; when profiling a `DEBUG_LOG=1` build, account for `IOLog`
  cost separately.
- Collect kernel time profiles to confirm the share of `AthSecurity::wipe`,
  `readCESnapshot`, `runtimeMMIOBegin`, `serviceHTTRxOne`, and
  `releaseRXBatch`.
- Run the host regression gate before any build/release step, per project
  release constraints, and verify no behavior regressions in RX validation,
  reorder/defrag, power save, and interrupt lifecycle tests.

## 7. Limitations

This audit is based on static source inspection only. No target hardware
profiling, packet-rate measurement, or runtime trace was collected in this
environment. Numeric estimates in this document are derived from code structure
and typical per-access costs, not measured values.

## 8. Supplemental verification (2026-12-27)

Follow-up review of five candidate findings and their exact trigger conditions:

1. **TX per-packet PCIe accesses — confirmed, worse than a 4-access estimate.**
   `submitDataPacket()` performs 14 snapshot reads plus doorbell write and
   readback (16 MMIO), plus DMA syncs and `OSSynchronizeIO()`. `serviceDataTX()`
   performs another 14-read snapshot per call and runs twice per worker pass
   while TX is pending. There is no doorbell batching. The readback mismatch
   path only increments `dataDoorbellUnconfirmed` and logs; rollback happens
   only when the write itself is not granted (`Ath10kNetwork.cpp:2132-2144`).
2. **RX byte-wise copy loops — partially confirmed.** Loops exist at
   `Ath10kConnection.hpp:3334-3335,3377-3378` (plus A-MSDU and `appendRXBatch`
   loops), but the default `-O2` build likely lowers them to `memcpy`/
   vectorized code. Explicit `bcopy`/`memcpy` is a low-risk cleanup; measure
   before treating it as a top bottleneck. The extra full-frame copies and
   volatile wipes remain higher-impact.
3. **RX reorder clone — confirmed as conditional.** `IOMalloc` + `bcopy` of
   ~17.5 KB occurs only when firmware reorder is off, a BA session matches, and
   the batch is genuinely out-of-order (`delta != 0`) and under the held-batch
   budget (`Ath10kRX.hpp:503-584`). Verify with `Ath10kRxReorderQueued`; note
   the subsequent ~17.5 KB volatile wipe per released batch.
4. **RX reserve depletion — partially confirmed.** Refill runs on an
   independent work loop, 64 entries per firing, rearming at 1 ms below 128 or
   10 ms otherwise (`Ath10kRXReserveRuntime.hpp:114-127`). Bursts above that
   refill rate can exhaust the reserve, but a miss falls back to direct
   allocation instead of dropping; drops occur only if allocation/copy fails.
   Validate with `Ath10kRxReserveMisses` and `Ath10kRxReserveFailures`.
5. **Unthrottled error logs — partially confirmed.** `submit-failed`,
   `ce-overrun`, `completion-sync-timeout`, and `command-sync-timeout` are not
   rate-limited (`Ath10kNetwork.cpp:659,2206,2213,2240`), but they are compiled
   out with default `DEBUG_LOG=0`, and in debug builds they fire at state
   transition/teardown rather than per packet (`submit-failed` sets
   `stage = Failed`; the CE errors terminate the runtime, with timeout paths
   gated by `oldestPendingAge() >= 5000`). Convert to `_RL` for consistency.
