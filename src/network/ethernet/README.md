# Ethernet adapter path

`Ath10kNetwork.cpp` is the existing network-interface/data-path implementation moved
here without changing its logic. `Ath10kPCIDevice` remains the sole
`IOEthernetController` and owner of the hardware lifecycle in this migration step.

The physical device owns the shared radio registry, and the controller's
`EthernetAdapter` facade references that registry while managing Ethernet
lease and attachment bookkeeping. `interfaceDidAttach()` is called only after
`attachInterface()` succeeds and acquires the radio lease. On a claim failure,
the controller rolls the IOKit attachment back. `interfaceWillDetach()` is
called at teardown start, before `detachInterface()`, and is safe to call from
both `stop()` and `free()`. The facade tracks whether attachment ownership is
active, but does not own the `IONetworkInterface` pointer or invoke IOKit
attach/detach. This is an incremental lifecycle boundary, not yet a standalone
IONetworkController/IOEthernetController object. TX/RX, WorkLoop and IOKit
overrides remain on `Ath10kPCIDevice` until a separate controller composition
design is validated.


The controller delegates model naming, VLAN feature-bit selection, and medium
validation to the IOKit-independent `EthernetAdapterPolicy` in
`Ath10kAdapter.hpp`. IOKit callbacks remain implemented by
`Ath10kPCIDevice`; the policy contains no IOKit types and is host-testable.

The independent interface/Wi-Fi enable inputs are stored in
`EthernetInterfaceLifecycle`. `Ath10kPCIDevice` still coordinates all side
effects and publishes the existing properties; this extraction does not move
scan, connection, queue, or link operations into the policy object.

Carrier admission is delegated to the IOKit-independent `EthernetLinkPolicy`.
It evaluates the requested state and existing runtime gates only. RX cleanup,
output-queue transitions, and `setLinkStatus()` remain in
`Ath10kPCIDevice::networkLink()` to preserve IOKit ordering and side effects.


The carrier bit is stored in the host-testable `EthernetLinkState`; the
controller uses its transition result to suppress duplicate IOKit link
notifications. Down-path RX/TX cleanup deliberately precedes that transition
check, preserving cleanup on repeated down requests.

Medium construction parameters and type validation are delegated to the
IOKit-independent `EthernetMediumPolicy`. The controller continues to own
`IONetworkMedium` allocation/release, dictionary publication, current-medium
selection, and IOKit error mapping.

The registry-property contract is centralized in
`EthernetInterfaceProperties`: interface name, model, user-visible name, and
product name share the existing product label. Both interface configuration
and network preparation use these definitions while retaining property
publication in the IOKit controller.

Promiscuous/multicast capability admission is delegated to the host-testable
`EthernetCapabilityPolicy`. Existing behavior is preserved: enabling
promiscuous mode is rejected, disabling it succeeds without action, multicast
filtering is supported, and list arguments are checked against the existing
4096-entry API bound before the WMI WorkLoop is entered. Per-address multicast
validation, bounded hardware/software filter state, and WMI serialization
remain in the controller and `MulticastFilter`; per-frame destination admission
uses the host-testable `EthernetRxFilterPolicy`. Unicast and broadcast bypass
multicast subscription checks, while ordinary multicast obeys the enable flag,
subscription table, and overflow pass-all behavior. RX parsing, counters, and
firmware command paths did not move.

See [`BOUNDARY-AUDIT.md`](BOUNDARY-AUDIT.md) for the current ownership map,
observed teardown ordering, and the safe sequence for future extractions. No
additional runtime ownership was moved as part of that audit.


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
