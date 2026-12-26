#include <cassert>
#include "../src/network/Ath10kAdapter.hpp"

int main()
{
    using Ath10kNetwork::AdapterKind;
    using Ath10kNetwork::EthernetAdapterPolicy;
    using Ath10kNetwork::EthernetInterfaceProperties;
    using Ath10kNetwork::EthernetMediumPolicy;
    using Ath10kNetwork::EthernetCapabilityPolicy;
    using Ath10kNetwork::EthernetRxFilterPolicy;
    using Ath10kNetwork::EthernetInterfaceLifecycle;
    using Ath10kNetwork::EthernetLinkPolicy;
    using Ath10kNetwork::EthernetLinkState;
    using Ath10kNetwork::EthernetRxDeliveryState;

    // Ethernet presentation policy is independent of IOKit and can be
    // exercised on the host. Hardware VLAN is intentionally not advertised.
    static_assert(EthernetAdapterPolicy::kModelName[0] == 'A', "stable model name");
    assert(EthernetInterfaceProperties::interfaceName()[0] == 'A');
    assert(EthernetInterfaceProperties::modelName()[0] == 'A');
    assert(EthernetInterfaceProperties::userVisibleName()[0] == 'A');
    assert(EthernetInterfaceProperties::productName()[0] == 'A');
    assert(EthernetInterfaceProperties::kInterfaceNameKey[0] == 'I');
    assert(EthernetInterfaceProperties::kModelKey[0] == 'I');
    assert(EthernetInterfaceProperties::kUserVisibleNameKey[0] == 'I');
    constexpr uint32_t hardwareVlan = 0x04;
    constexpr uint32_t softwareVlan = 0x08;
    constexpr uint32_t baseFeatures = 0x17;
    static_assert(EthernetAdapterPolicy::features(baseFeatures, hardwareVlan, softwareVlan) == 0x1b,
                  "software VLAN replaces hardware VLAN");
    static_assert(EthernetMediumPolicy::type(1) == 1, "publish Ethernet auto type");
    static_assert(EthernetMediumPolicy::speed() == 0, "auto medium has no fixed speed");
    static_assert(EthernetMediumPolicy::supports(1, 1), "auto medium accepted");
    static_assert(!EthernetMediumPolicy::supports(2, 1), "other medium rejected");
    // Capability policy preserves the existing receive-filter contract:
    // promiscuous enable is rejected, disable is a successful no-op, and
    // multicast lists are bounded before entering the WMI WorkLoop.
    static_assert(!EthernetCapabilityPolicy::supportsPromiscuousMode(true), "promiscuous mode unsupported");
    static_assert(EthernetCapabilityPolicy::supportsPromiscuousMode(false), "promiscuous disable accepted");
    static_assert(EthernetCapabilityPolicy::supportsMulticastFiltering(), "multicast filtering supported");
    static_assert(EthernetCapabilityPolicy::validMulticastListArguments(0, false), "empty list may be null");
    static_assert(EthernetCapabilityPolicy::validMulticastListArguments(64, true), "normal list accepted");
    static_assert(EthernetCapabilityPolicy::validMulticastListArguments(4096, true), "maximum list accepted");
    static_assert(!EthernetCapabilityPolicy::validMulticastListArguments(4097, true), "oversized list rejected");
    static_assert(!EthernetCapabilityPolicy::validMulticastListArguments(1, false), "null non-empty list rejected");
    // RX destination admission preserves unicast/broadcast bypass, multicast
    // subscription matching, disabled-filter behavior, and overflow fallback.
    const uint8_t subscribed[] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0x01 };
    const uint8_t otherMulticast[] = { 0x33, 0x33, 0x00, 0x00, 0x00, 0x01 };
    const uint8_t broadcast[] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    const uint8_t unicast[] = { 0x02, 0x01, 0x02, 0x03, 0x04, 0x05 };
    assert(EthernetRxFilterPolicy::accepts(subscribed, true, false, subscribed, 1));
    assert(!EthernetRxFilterPolicy::accepts(otherMulticast, true, false, subscribed, 1));
    assert(EthernetRxFilterPolicy::accepts(broadcast, false, false, subscribed, 1));
    assert(EthernetRxFilterPolicy::accepts(unicast, false, false, subscribed, 1));
    assert(!EthernetRxFilterPolicy::accepts(subscribed, false, false, subscribed, 1));
    assert(EthernetRxFilterPolicy::accepts(otherMulticast, true, true, nullptr, 0));
    assert(!EthernetRxFilterPolicy::accepts(otherMulticast, true, false, nullptr, 0));
    // Carrier is admitted only when every independent runtime gate allows it.
    assert(EthernetLinkPolicy::admitted(true, true, false, true, false));
    assert(!EthernetLinkPolicy::admitted(false, true, false, true, false));
    assert(!EthernetLinkPolicy::admitted(true, false, false, true, false));
    assert(!EthernetLinkPolicy::admitted(true, true, true, true, false));
    assert(!EthernetLinkPolicy::admitted(true, true, false, false, false));
    assert(!EthernetLinkPolicy::admitted(true, true, false, true, true));
    // A down request must remain down even when all runtime gates are ready.
    assert(!EthernetLinkPolicy::admitted(false, true, false, true, false));

    // Link state owns only transition bookkeeping. Repeated down requests
    // are no-ops at the state layer, while controller cleanup still runs first.
    EthernetLinkState linkState;
    assert(!linkState.isUp());
    assert(!linkState.transition(false));
    assert(linkState.transition(true));
    assert(linkState.isUp());
    assert(!linkState.transition(true));
    assert(linkState.transition(false));
    assert(!linkState.isUp());
    assert(!linkState.transition(false));

    // RX delivery bookkeeping counts only packets queued in batch mode.
    // Taking a flush count resets the batch without owning packets or queues.
    EthernetRxDeliveryState delivery;
    assert(!delivery.batchEnabled());
    assert(!delivery.noteQueuedPacket(2));
    assert(delivery.queued() == 0);
    delivery.setBatchEnabled(true);
    assert(!delivery.noteQueuedPacket(2));
    assert(delivery.queued() == 1);
    assert(delivery.noteQueuedPacket(2));
    assert(delivery.queued() == 2);
    assert(delivery.takeQueuedForFlush() == 2);
    assert(delivery.queued() == 0);
    assert(delivery.takeQueuedForFlush() == 0);
    delivery.setBatchEnabled(false);
    assert(!delivery.noteQueuedPacket(2));
    assert(delivery.queued() == 0);

    // Interface and Wi-Fi enable intents are independent. Toggling one must
    // never overwrite the other, and repeated requests are no-ops.
    EthernetInterfaceLifecycle lifecycle;
    assert(!lifecycle.interfaceEnabled());
    assert(lifecycle.wifiEnabled());
    assert(!lifecycle.networkEnabled());
    assert(lifecycle.setIntent(true, false)); // interface enabled
    assert(lifecycle.networkEnabled());
    assert(lifecycle.setIntent(false, true)); // Wi-Fi disabled
    assert(lifecycle.interfaceEnabled());
    assert(!lifecycle.wifiEnabled());
    assert(!lifecycle.networkEnabled());
    assert(!lifecycle.setIntent(false, true)); // idempotent
    assert(lifecycle.setIntent(true, true));
    assert(lifecycle.networkEnabled());
    assert(lifecycle.setIntent(false, false));
    assert(!lifecycle.interfaceEnabled());
    assert(lifecycle.wifiEnabled());
    assert(!lifecycle.networkEnabled());

    Ath10kNetwork::AdapterOwnership ownership;
    assert(!ownership.owned());
    assert(!ownership.claim(AdapterKind::None));
    assert(ownership.claim(AdapterKind::Ethernet));
    assert(ownership.owner() == AdapterKind::Ethernet);
    assert(ownership.claim(AdapterKind::Ethernet)); // idempotent same owner
    assert(!ownership.claim(AdapterKind::Airport)); // never dual-own radio
    assert(!ownership.release(AdapterKind::Airport));
    assert(ownership.owner() == AdapterKind::Ethernet);
    assert(ownership.release(AdapterKind::Ethernet));
    assert(!ownership.owned());
    assert(!ownership.release(AdapterKind::Ethernet));
    assert(ownership.claim(AdapterKind::Airport)); // future path can claim after release
    assert(ownership.owner() == AdapterKind::Airport);
    assert(ownership.release(AdapterKind::Airport));

    // Ethernet's lifecycle wrapper is idempotent and cannot release another
    // adapter's lease. A future Airport adapter must use the same registry.
    Ath10kNetwork::EthernetAdapterLease ethernet(ownership);
    assert(!ethernet.active());
    assert(ethernet.activate());
    assert(ethernet.active());
    assert(ethernet.activate());
    assert(ownership.owner() == AdapterKind::Ethernet);
    assert(ownership.release(AdapterKind::Ethernet)); // simulate invariant violation
    assert(!ethernet.deactivate()); // lease detects lost ownership
    assert(!ethernet.active());
    assert(ownership.claim(AdapterKind::Airport));
    assert(!ethernet.activate());
    assert(ownership.owner() == AdapterKind::Airport);
    assert(ownership.release(AdapterKind::Airport));
    assert(ethernet.activate());
    assert(ethernet.deactivate());
    assert(!ethernet.active());
    assert(ethernet.deactivate());
    // The facade is the controller's single composition point for Ethernet
    // ownership, independent enable intents, and carrier bookkeeping.
    Ath10kNetwork::AdapterOwnership adapterOwnership;
    Ath10kNetwork::EthernetAdapter<> adapter(adapterOwnership);
    assert(!adapter.active());
    assert(!adapter.interfaceEnabled());
    assert(adapter.wifiEnabled());
    assert(!adapter.networkEnabled());
    assert(adapter.activate());
    assert(adapter.owner() == AdapterKind::Ethernet);
    assert(adapterOwnership.owner() == AdapterKind::Ethernet);
    assert(adapter.setEnableIntent(true, false));
    assert(adapter.networkEnabled());
    assert(adapter.setEnableIntent(false, true));
    assert(adapter.interfaceEnabled() && !adapter.wifiEnabled());
    assert(!adapter.networkEnabled());
    assert(adapter.transitionLink(true));
    assert(adapter.linkUp());
    assert(!adapter.transitionLink(true));
    assert(adapter.transitionLink(false));
    assert(!adapter.linkUp());
    assert(adapter.deactivate());
    assert(!adapter.active());

    // The facade couples successful IOKit attachment to the radio lease.
    // A failed claim must leave the interface lifecycle detached, while
    // teardown releases ownership idempotently before IOKit detach.
    Ath10kNetwork::AdapterOwnership attachedOwnership;
    Ath10kNetwork::EthernetAdapter<> attachedAdapter(attachedOwnership);
    assert(!attachedAdapter.interfaceAttached());
    assert(attachedAdapter.interfaceDidAttach());
    assert(attachedAdapter.interfaceAttached());
    assert(attachedAdapter.active());
    assert(attachedOwnership.owner() == AdapterKind::Ethernet);
    assert(attachedAdapter.interfaceDidAttach()); // duplicate callback is safe
    assert(attachedAdapter.interfaceWillDetach());
    assert(!attachedAdapter.interfaceAttached());
    assert(!attachedAdapter.active());
    assert(attachedOwnership.owner() == AdapterKind::None);
    assert(attachedAdapter.interfaceWillDetach()); // repeated teardown is safe

    // The shared physical-device registry prevents a future Airport adapter
    // from claiming the radio while Ethernet is attached.
    Ath10kNetwork::AdapterOwnership sharedRadio;
    Ath10kNetwork::EthernetAdapter<> ethernetOnSharedRadio(sharedRadio);
    assert(ethernetOnSharedRadio.interfaceDidAttach());
    assert(!sharedRadio.claim(AdapterKind::Airport));
    assert(ethernetOnSharedRadio.interfaceWillDetach());
    assert(sharedRadio.claim(AdapterKind::Airport));
    assert(sharedRadio.release(AdapterKind::Airport));

    // EthernetAdapter exposes the delivery bookkeeping without moving the
    // IOKit input/flush calls out of the controller.
    Ath10kNetwork::AdapterOwnership deliveryOwnership;
    Ath10kNetwork::EthernetAdapter<> deliveryAdapter(deliveryOwnership);
    deliveryAdapter.setRXBatchEnabled(true);
    assert(deliveryAdapter.rxBatchEnabled());
    assert(!deliveryAdapter.noteRXPacketQueued(3));
    assert(!deliveryAdapter.noteRXPacketQueued(3));
    assert(deliveryAdapter.noteRXPacketQueued(3));
    assert(deliveryAdapter.rxQueued() == 3);
    assert(deliveryAdapter.takeRXQueuedForFlush() == 3);
    assert(deliveryAdapter.rxQueued() == 0);
    deliveryAdapter.setRXBatchEnabled(false);
    assert(!deliveryAdapter.rxBatchEnabled());


}
