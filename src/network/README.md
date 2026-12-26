# Network adapter boundary

`Ath10kAdapter.hpp` currently provides a small, IOKit-independent exclusive
ownership primitive for the single physical QCA radio. The existing
`IOEthernetController` path claims `AdapterKind::Ethernet` through the
`EthernetAdapter` facade after successful interface attachment and releases
it during teardown. `AdapterKind::Airport` is reserved for a future, separate
`IO80211Controller` implementation.

This primitive is not an adapter implementation and does not perform a live
handoff. A future handoff must stop queues, drain TX/RX and EAPOL work, quiesce
DMA/CE/IRQ ownership, detach the current interface, and only then release and
claim the next adapter under the device's serialized lifecycle gate.

The physical device owns the shared `AdapterOwnership` registry; the
`EthernetAdapter` facade holds a reference to it, owns the Ethernet lease, and
couples that lease to the interface lifecycle. `interfaceDidAttach()` acquires the radio lease only
following a successful `attachInterface()`; a failed claim leaves the facade
unattached so the controller can roll back the IOKit attachment.
`interfaceWillDetach()` releases the lease at teardown start, before the
controller calls `detachInterface()`. Both `stop()` and `free()` invoke this
operation, which is idempotent. The facade does not own the IOKit interface
pointer or perform attach/detach itself. Calls remain serialized by the
existing device lifecycle path; this is not a lock or live handoff.


`EthernetAdapterPolicy` now owns the IOKit-independent presentation rules used
by the Ethernet controller: the model name, software-VLAN feature selection,
and accepted auto-medium type. The controller still implements the IOKit
virtual methods and supplies platform constants; policy tests run without
IOKit. This is deliberately a narrow composition seam, not a separate
IOEthernetController or a change to packet handling.

`EthernetInterfaceLifecycle` now owns the two independent presentation intents:
interface enable (from `IOEthernetController::enable/disable`) and Wi-Fi enable
(from the user control path). Effective network enable is their conjunction.
The controller retains the side effects—scan cancellation, connection
cancellation, link transitions, and property publication—while the policy
object only stores intent and reports whether an input changed. This keeps
those IOKit/runtime effects out of the host-testable policy and prevents one
enable source from overwriting the other.

`EthernetLinkPolicy` now isolates the carrier-admission predicate: an up request
is accepted only when the effective interface/Wi-Fi enable state is true, no
connection cancellation is pending, runtime is active, and disconnect is idle.
The controller still owns RX flushing/reorder reset, output-queue stop/flush/start,
and `setLinkStatus()`; only the pure decision is host-tested.


`EthernetLinkState` now owns the published carrier bit and exposes an explicit
transition operation. `networkLink()` performs down-path TX/RX cleanup before
checking whether the state actually changed. This ordering is intentional: a
repeated down request remains a cleanup request even when carrier is already
down. Queue notifications and `setLinkStatus()` still execute only for real
state transitions in the IOKit controller.

`EthernetMediumPolicy` now isolates the IOKit-independent medium contract:
Ethernet-auto type selection, the auto-medium speed value, and validation of
requested medium types. `Ath10kPCIDevice` still allocates/releases
`IONetworkMedium`, publishes the dictionary, selects the current medium, and
handles IOKit return codes. No IOKit object ownership moved into the policy.

`EthernetInterfaceProperties` centralizes the stable IOKit registry-property
keys and presentation values (interface name, model, user-visible name, and
product name). Both `configureInterface()` and network preparation consume the
same contract. The controller still performs all `setProperty()` calls; this
is a consistency boundary, not a change to registry publication timing.

`EthernetCapabilityPolicy` centralizes receive-filter admission: promiscuous
mode remains unsupported (disabling it remains a successful no-op), multicast
filtering remains supported, and multicast-list pointer/count arguments are
bounded before entering the WMI WorkLoop. The controller still serializes mode
and list updates, validates individual multicast addresses in
`MulticastFilter::configure()`, and owns all firmware/runtime filter state.
Per-frame destination admission is delegated to `EthernetRxFilterPolicy`:
unicast and broadcast always pass, multicast obeys the enable flag and
subscription table, and overflow mode passes all multicast. The filter table,
RX parsing, counters, and delivery path remain in their existing owners.


`EthernetAdapter` is now the controller's single composition member for the
Ethernet-side radio lease, independent interface/Wi-Fi enable intents, and
published carrier bookkeeping. `Ath10kPCIDevice` delegates those state reads
and transitions through this facade. The facade deliberately does not own an
`IOEthernetInterface`, WorkLoop, output queue, medium dictionary, DMA buffer,
firmware command, or RX/TX operation; all IOKit and hardware side effects stay
in the controller. Its calls remain serialized by the existing device
lifecycle/WorkLoop contract. This is a composition seam, not live adapter
switching and not yet a standalone Ethernet adapter implementation.

The current member-by-member ownership classification and the lifecycle hazards
that constrain further extraction are recorded in
[`ethernet/BOUNDARY-AUDIT.md`](ethernet/BOUNDARY-AUDIT.md). The audit is
intentionally conservative: IOKit objects, RX reserve resources, TX DMA buffers,
and connection/session state remain with their current owners until their
cross-layer lifetimes can be extracted and regression-tested as complete units.


`EthernetRxDeliveryState` now owns only the Ethernet-side RX batching flag and
queued-packet count. `EthernetAdapter` exposes the narrow bookkeeping API; the
controller still owns packet allocation, `inputPacket()`,
`flushInputQueue()`, RX reserve resources, and performance counters. The state
is updated on the existing serialized runtime-worker path. No mbuf, queue, lock,
WorkLoop, or RX parsing ownership moved, and the packet delivery ordering is
unchanged.


RX reserve initialization remains in the runtime/controller layer. Partial
construction failures are rolled back immediately, while individual mbuf
priming failures remain recoverable and retain direct-allocation fallback. The
bounded packet-pointer storage and count are encapsulated by
`Ath10kRXReserveRuntime` alongside the refill/dequeue algorithms and
Timer/WorkLoop/IOSimpleLock lifecycle. `Ath10kPCIDevice` supplies mbuf
allocation/free/validation callbacks; EthernetAdapter no longer stores reserve
state.
