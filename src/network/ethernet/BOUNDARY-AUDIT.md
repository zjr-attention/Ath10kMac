# Ethernet Adapter Boundary Audit

Status: incremental implementation audit. The current implementation remains
one `Ath10kPCIDevice` implementing `IOEthernetController`; selected Ethernet
presentation and RX-delivery bookkeeping now live behind a host-testable façade.

## Current ownership map

| State / resource | Current owner | Architectural classification | Decision |
|---|---|---|---|
| `_adapterOwnership` | `Ath10kPCIDevice` | Shared Hardware Core | Keep on the physical device. It is the single-radio arbitration point shared by Ethernet and the future Airport adapter. |
| `_ethernetAdapter` and its lease, interface/Wi-Fi enable intents, carrier bit, attachment bookkeeping | `Ath10kPCIDevice` via `EthernetAdapter` | Ethernet presentation | Already composed behind the façade. Keep serialized by the existing device lifecycle / WorkLoop contract. |
| `_networkInterface` | `Ath10kPCIDevice` | IOKit controller resource | Keep at the controller boundary. The controller owns `attachInterface`, `detachInterface`, retain/release, and the pointer lifetime. Do not put an `IONetworkInterface*` in the host-testable policy layer. |
| `_networkWorkLoop` | `Ath10kPCIDevice` | IOKit controller resource | Keep at the controller boundary for now. `createWorkLoop`, `getWorkLoop`, and release are `IOEthernetController` lifecycle operations. |
| `configureInterface`, `newModelString`, `createWorkLoop`, `getWorkLoop`, `createOutputQueue`, `getFeatures`, `getHardwareAddress`, `selectMedium`, `enable`, `disable`, multicast and output callbacks | `Ath10kPCIDevice` | IOKit controller entry points | Must remain overrides on the `IOEthernetController` subclass. Delegate only pure decisions or narrow operations; do not move the overrides into a plain C++ object. |
| RX batch-enabled flag and queued-packet count | `Ath10kPCIDevice` via `EthernetAdapter` | Ethernet RX delivery bookkeeping | Extracted into `EthernetRxDeliveryState`; keep packet ownership, IOKit calls, and performance counters in the controller/runtime layer. |
| RX reserve runtime handles and lifecycle | `Ath10kRXReserveRuntime` owned by `Ath10kPCIDevice` | Runtime scheduling and synchronization | Dedicated object owns WorkLoop/Timer/Lock creation, arming, drain, and handle release; device remains packet allocator/delegate. |
| RX reserve packet-pointer storage and count | `Ath10kRXReserveRuntime<mbuf_t, Capacity>` | Runtime-owned bounded storage | Runtime now owns the fixed-capacity packet array, count, refill/dequeue algorithms, and lock-protected teardown drain; the device supplies allocation/free/validation callbacks. |
| `_dataTXStalled` | `Ath10kPCIDevice` | TX scheduler / Ethernet queue backpressure | Defer. It is read and cleared alongside DMA slot availability, connection authorization, runtime state, power gating, and output queue operations. |
| `_dataBuffers` | `Ath10kPCIDevice` | Shared TX data path and DMA resources | Keep with the current hardware/data-path owner. These are DMA mappings and command/fragment buffers, not ordinary adapter presentation state. Never move them as part of an interface-policy extraction. |
| `_connection` including `multicast` state | `Ath10kPCIDevice` | Station Engine / connection session | Keep in the connection state for now. Multicast delivery policy is Ethernet-facing, but counters, snapshots, WMI configuration and connection publication currently share this state. A future split needs an explicit state migration and compatibility review. |
| `_connectionEcho`, connection/security command buffers | `Ath10kPCIDevice` | Station Engine plus Shared Hardware Core resources | Keep. They participate in association, authorization, WMI transactions and DMA lifetime rather than Ethernet presentation alone. |
| `_perf` | `Ath10kPCIDevice` | Cross-layer runtime diagnostics | Keep centralized until counters are split by producer/consumer; it is not Ethernet-only. |

## Lifecycle constraints observed

1. `prepareNetwork()` allocates RX reserve and TX DMA buffers, publishes the
   Ethernet medium and properties, calls `attachInterface()`, then calls
   `EthernetAdapter::interfaceDidAttach()` to acquire the shared radio lease.
   If lease acquisition fails, the controller detaches and releases the
   just-attached interface.
2. `stop()` and `free()` quiesce power/runtime first, then call
   `interfaceWillDetach()` before releasing RX reserve and other resources.
   `stop()` later detaches/releases `_networkInterface`; `free()` releases the
   network WorkLoop. Preserve this order unless a separate lifecycle proof and
   regression tests justify changing it.
3. `networkLink(false)` performs TX/RX/reorder cleanup before checking whether
   the carrier bit changed. Repeated down requests are meaningful cleanup
   requests and must not be optimized away by a state-object extraction.
4. Multicast mode/list requests are serialized on `_wmiWorkLoop`; frame
   admission occurs in the RX delivery path. The policy object must not take
   over WMI scheduling or mutate firmware state.
5. Output queue stop/flush from the output action can deadlock; queue operations
   and their existing gated execution context must remain unchanged.

## Safe extraction order

1. Keep the current façade and ownership registry as-is; add no second radio
   owner and no adapter switching path.
2. RX delivery bookkeeping extraction is complete: `EthernetRxDeliveryState`
   owns only the batch flag and queued count. Keep mbuf allocation,
   `inputPacket`, and flush calls in the controller/runtime boundary.
3. RX reserve storage/count, refill/dequeue algorithms, Timer, WorkLoop, and
   IOSimpleLock lifecycle now live in `Ath10kRXReserveRuntime`. The device only
   supplies mbuf allocation/free/validation callbacks and performance counters.
4. Treat TX backpressure separately from TX DMA ownership. A policy may decide
   whether a stopped queue can be restarted, but `_dataBuffers`, completion
   processing, authorization gates and DMA synchronization remain with the
   existing TX path.
5. Only after those seams are independently tested should a future
   `IOEthernetController` wrapper/delegate design be considered. The IOKit
   subclass remains the ABI/lifecycle boundary.

## Explicit non-goals

- No `IO80211Controller` implementation or private Apple Wi-Fi API use.
- No live Ethernet/Airport handoff.
- No movement of PCIe, DMA, CE, HTC/HTT, WMI, IRQ, firmware, power or security
  ownership into the Ethernet façade.
- No change to packet ordering, queue scheduling, RX filtering semantics,
  connection authorization, or teardown order.


## RX delivery bookkeeping extraction

`_rxDeliveryBatch` and `_rxDeliveryQueued` have been moved into the
IOKit-independent `EthernetRxDeliveryState`, composed by `EthernetAdapter`.
The controller toggles batch mode around its existing runtime-worker pass,
records a queued packet only after `inputPacket()` returns, and consumes the
queued count before calling `flushInputQueue()`. Flush statistics remain in
`PerformanceState`. This extraction deliberately excludes mbufs, RX reserve,
locks, WorkLoop, packet parsing, and IONetworkInterface ownership. Calls remain
serialized by the existing runtime worker; this state object adds no locking.


## RX reserve initialization rollback

RX reserve remains coordinated by the controller because its timer, separate
WorkLoop, IOSimpleLock, and mbuf ownership must be quiesced together. The
platform scheduling handles are now owned by `Ath10kRXReserveRuntime`.
`prepareRXReserve()` now asks `Ath10kRXReserveRuntime` to construct its
platform handles, drains any prior partial resource set before retrying, and
rolls back immediately if lock/work-loop/timer setup or timer arming fails. The bounded mbuf priming loop remains best-effort: allocation
shortage increments the existing failure counter and preserves direct mbuf
allocation fallback. `releaseRXReserve()` remains the single coordinated teardown path. The bounded pointer array/count have since moved into
`Ath10kRXReserveRuntime`; see the latest storage-boundary section below.


## RX reserve concurrent teardown audit

The RX reserve has two distinct execution domains. Refill timer callbacks run on
`Ath10kRXReserveRuntime` WorkLoop; `takeRXPacket()` is reached from the
serialized WMI/runtime RX consumer. Teardown therefore must drain both domains before freeing the shared
reserve lock or mbufs. `endWMIRuntime()` pauses the reserve timer while running
on the WMI control path, and `stop()` / `free()` call `releaseWMIRuntime()`
before `releaseRXReserve()`. The latter asks `Ath10kRXReserveRuntime` to enqueue a
synchronous no-op barrier on the reserve WorkLoop, then cancel/disable the timer.
This waits behind any in-flight callback without a device-owned stop action. The
device then frees reserve mbufs before the
Runtime object releases its timer, WorkLoop, and lock.

This is a lifecycle contract, not a new cross-thread lock: callers must not invoke
`releaseRXReserve()` while an RX consumer can still call `takeRXPacket()`. Host
tests verify source-level ordering and the extracted production-method tests
cover concurrent refill/take operations, but they cannot prove IOKit WorkLoop
scheduling semantics or native teardown behavior. A macOS runtime test remains
required before treating this as hardware-validated.


## RX reserve storage extraction

This section records the intermediate extraction stage. It is superseded by
“Runtime-owned reserve storage” below: the production fixed-capacity packet
array/count no longer live in the Ethernet façade, and the standalone
`EthernetRxReserveState` policy helper has been removed.


### RX reserve runtime resource bundle (migrated to Runtime owner)

This section records the intermediate resource-only stage. It is superseded by
the latest Runtime-owned storage update below. The WMI runtime must still be
stopped and drained before the reserve runtime is released.


## RX Reserve Runtime ownership update

`Ath10kRXReserveRuntime` now owns the dedicated WorkLoop, timer, simple lock,
phase transitions, timer arming, synchronous WorkLoop drain, and platform-handle
release. `Ath10kPCIDevice` remains the delegate for mbuf allocation/free, reserve
storage access, refill policy, and performance counters. The WMI runtime must still
be stopped/drained before `releaseRXReserve()`; the reserve WorkLoop is then drained
before reserve mbufs and runtime handles are released. This is a resource-lifecycle
extraction, not yet a fully independent RX reserve worker or adapter datapath.

## RX reserve runtime handle encapsulation

The Runtime owner no longer exposes raw `IOSimpleLock`, `IOTimerEventSource`,
or `IOWorkLoop` handles to the device. Callers use `lockReserve()` /
`unlockReserve()` for the bounded reserve critical section, `ownsTimer()` for
callback identity, `rearm()` for timer scheduling, and `stopTimer()` for
cancellation. This keeps platform-handle operations behind the Runtime
boundary while leaving the existing allocation/free delegate and reserve
storage in their current owners. The Ethernet statistics publisher now checks
`hasTimer()` rather than inspecting the timer pointer. This is intentionally
an incremental encapsulation: refill/take policy and the callback entry point
remain on `Ath10kPCIDevice` pending a separately tested delegate extraction.


### RX Reserve algorithm ownership update

This section records the intermediate algorithm-only stage. It is superseded
by the latest Runtime-owned storage update below.

## RX Reserve timer policy extraction

`Ath10kRXReserveRuntime::timerFired()` now owns timer identity validation,
active-state admission, low-water inspection, the 1ms/10ms rearm decision, and
rearm-failure accounting. `Ath10kPCIDevice::rxReserveTimerFired()` is reduced
to the IOKit-required `OSObject` trampoline and supplies only the refill
callback plus the device counter references. Teardown no longer
needs a device-owned `stopRXReserve` action: the Runtime queues a synchronous
no-op barrier on its dedicated WorkLoop, then cancels/disables the timer before
transitioning the phase. The WMI runtime is still drained first, and reserve
mbufs are still freed only after the reserve WorkLoop barrier. A host test now
compiles the production Runtime header against small IOKit stubs and exercises
timer identity, low-water cadence, rearm failure, and barrier-based drain.

## RX Reserve diagnostic snapshot boundary

The Ethernet statistics publisher no longer acquires/releases the Runtime's
reserve lock itself. It requests a `snapshot()` from
`Ath10kRXReserveRuntime`, which copies queue depth and the reserve hit/miss/
refill/failure counters while holding the same lock used by refill, dequeue,
and timer rearm accounting. This keeps lock pairing and the synchronization
primitive's lifetime entirely inside the Runtime. The production-header host
test now also exercises the Runtime's actual refill/take algorithms and
snapshot API, including reserve hits and direct-allocation fallback.

## Runtime-owned reserve storage (latest boundary update)

The former `EthernetRxReserveState`/`EthernetAdapter` storage seam has been
removed from the production composition. `Ath10kRXReserveRuntime<Packet,
Capacity>` now owns its fixed-capacity packet array and count, and its own
`refill()`, `take()`, `count()`, and `releasePackets()` operations. The runtime
holds its IOSimpleLock only while inspecting or mutating queue membership and
counters; packet allocation, validation, and freeing remain callbacks and run
outside the lock. Teardown first drains the reserve WorkLoop, then drains queued
packets through the device's free callback, and only then releases Timer,
WorkLoop, and lock handles. This extraction does not change the WMI consumer
WorkLoop contract: `releaseRXReserve()` must still be called only after the WMI
runtime consumer has stopped and drained.

At this intermediate stage the IOTimerEventSource callback owner was
`Ath10kPCIDevice`. This was superseded by the callback-owner proxy described in
"RX Reserve Timer callback owner proxy" below.

## RX Reserve ownership and teardown hardening (2026-12-20)

`Ath10kRXReserveRuntime` is now explicitly non-copyable and non-movable because
it owns unique IOKit handles and packet pointers; copying or moving it could
otherwise duplicate callback context and resource ownership. Reserve hit/miss,
refill, and failure counters are updated while holding the Runtime lock, and
`snapshot()` reads the Runtime-owned counters and queue depth under that same
lock. Device performance counters retained for compatibility are mirrored
inside the same critical sections rather than being independently updated.

Teardown now treats the synchronous WorkLoop barrier as a required condition,
not a best-effort action. `drain()` returns failure without cancelling the
Timer or marking the Runtime drained when `runAction()` fails. `releaseHandles()`
refuses to destroy resources until the Runtime is in `Releasing` and a barrier
has completed successfully. The device teardown path can retry a failed drain
without losing the handles needed to make that retry. Refill is accepted only
while Preparing/Active; packet dequeue uses the reserve only while Active and
falls back to direct allocation otherwise.


## RX Reserve Timer callback owner proxy (2026-12-20)

The RX-reserve timer no longer uses `Ath10kPCIDevice` itself as the
`IOTimerEventSource` owner. A small `Ath10kRXReserveTimerContext` OSObject is
allocated for each prepared reserve runtime and carries a non-owning device
pointer. The static device trampoline casts the callback owner to this context
and then delegates timer policy to `Ath10kRXReserveRuntime`. The context is
owned by the device and is deliberately not released until the Runtime has
successfully drained its dedicated WorkLoop, removed/released the event source,
and released its platform handles. Only then is the non-owning device pointer
cleared and the context released. This avoids making the callback context retain
the device (which would create an ownership cycle) while ensuring it outlives
all possible timer callbacks under the synchronous drain contract. Native
macOS SDK compilation and hardware teardown validation remain required.


## RX Reserve packet delegate boundary (2026-12-20)

The packet-specific operations are now expressed by the narrow
`Ath10kRXReserveDelegate<Packet>` contract: allocation, validation, freeing,
and packet finalization. `Ath10kPCIDevice` implements this interface for mbufs;
`Ath10kRXReserveRuntime` no longer receives four unrelated per-call lambdas
for refill/take/release. Queue ownership, lock discipline, refill/dequeue
policy, and timer scheduling remain in Runtime. This is an explicit boundary,
not yet a separately instantiated service: the delegate implementation still
uses the controller's existing `allocatePacket()` / `freePacket()` facilities.
Native macOS SDK and hardware validation remain outstanding.

### Station Engine PHY policy extraction

HT Basic-MCS validation/rate extraction and width-independent Short-GI and
negotiated-width decisions now live in `src/wireless/Ath10kStationEngine.hpp`.
The connection transaction retains firmware/RF-chain constraints, regulatory
and DFS checks, VHT operation parsing, and association commit. No regulatory
logic or hardware capability assumptions were moved into Station Engine.

## Station Engine RSN compatibility boundary

The RSN IE parser remains centralized in `src/shared/Ath10kSecurity.hpp`;
`inspectWPA2()` returns a bounded `RSNCapabilities` summary. Connection-time
compatibility decisions now live in `Ath10kWireless::RSNCompatibilityPolicy`
in `src/wireless/Ath10kStationEngine.hpp` and are used by BSS cache admission,
configured-BSS selection, and Association Response validation. The existing
`AthSecurity::supportsWPA2()` wrapper remains for the supplicant and control
reporting paths, so parsing semantics are not duplicated. EAPOL, MIC/replay
validation, key installation, and kernel-side port authorization remain in
the security execution path and were not moved into Station Engine.
