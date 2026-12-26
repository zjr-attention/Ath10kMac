#pragma once
#include <stdint.h>

// Logical ownership of the single physical QCA radio. This is deliberately
// independent of IOKit so host tests can verify exclusivity. It does not
// initialize hardware or perform an adapter handoff.
namespace Ath10kNetwork {
enum class AdapterKind : uint8_t { None = 0, Ethernet = 1, Airport = 2 };

class AdapterOwnership {
public:
    bool claim(AdapterKind requested)
    {
        if (requested == AdapterKind::None)
            return false;
        if (_owner == requested)
            return true;
        if (_owner != AdapterKind::None)
            return false;
        _owner = requested;
        return true;
    }

    bool release(AdapterKind requested)
    {
        if (requested == AdapterKind::None || _owner != requested)
            return false;
        _owner = AdapterKind::None;
        return true;
    }

    AdapterKind owner() const { return _owner; }
    bool owned() const { return _owner != AdapterKind::None; }

private:
    AdapterKind _owner = AdapterKind::None;
};

// Per-adapter lease. The shared ownership registry remains the single source
// of truth; this object makes Ethernet's acquire/release lifecycle explicit.
// All operations must be serialized by the device lifecycle gate. This is not
// a lock and intentionally does not introduce cross-thread synchronization.
// Host-testable Ethernet presentation policy. IOKit types stay at the
// controller boundary; callers pass the platform feature bits and medium ID.
class EthernetAdapterPolicy {
public:
    static constexpr const char *kModelName = "Ath10k WLAN Adapter";

    static constexpr uint32_t features(uint32_t controllerFeatures,
                                       uint32_t hardwareVlanFeature,
                                       uint32_t softwareVlanFeature)
    {
        return (controllerFeatures & ~hardwareVlanFeature) | softwareVlanFeature;
    }

};
// Stable registry-property contract for the Ethernet presentation. This only
// centralizes keys and values; IOKit property objects and publication remain
// owned by Ath10kPCIDevice.
class EthernetInterfaceProperties {
public:
    static constexpr const char *kInterfaceNameKey = "IOInterfaceName";
    static constexpr const char *kModelKey = "IOModel";
    static constexpr const char *kUserVisibleNameKey = "IOUserVisibleName";
    static constexpr const char *kProductNameKey = "Product Name";

    static constexpr const char *interfaceName() { return EthernetAdapterPolicy::kModelName; }
    static constexpr const char *modelName() { return EthernetAdapterPolicy::kModelName; }
    static constexpr const char *userVisibleName() { return EthernetAdapterPolicy::kModelName; }
    static constexpr const char *productName() { return EthernetAdapterPolicy::kModelName; }
};

// IONetworkMedium policy without IOKit ownership. The controller supplies the
// platform's Ethernet-auto type and remains responsible for allocating,
// publishing, selecting, and releasing IONetworkMedium objects.
class EthernetMediumPolicy {
public:
    static constexpr uint32_t speed() { return 0; }

    static constexpr uint32_t type(uint32_t ethernetAutoType) { return ethernetAutoType; }

    static constexpr bool supports(uint32_t mediumType, uint32_t ethernetAutoType)
    {
        return mediumType == type(ethernetAutoType);
    }
};
// Capability admission for Ethernet receive filtering. The controller still
// serializes multicast updates on its WMI WorkLoop and owns the firmware/runtime
// filter state. Promiscuous receive is deliberately unsupported; disabling it
// remains a successful no-op for compatibility with the network stack.
class EthernetCapabilityPolicy {
public:
    static constexpr uint32_t kMaximumMulticastAddresses = 4096;

    static constexpr bool supportsPromiscuousMode(bool active) { return !active; }

    static constexpr bool validMulticastListArguments(uint32_t count, bool hasList)
    {
        return count <= kMaximumMulticastAddresses && (count == 0 || hasList);
    }

    static constexpr bool supportsMulticastFiltering() { return true; }
};
// Per-frame Ethernet destination admission. The caller owns the subscription
// table and RX parsing; this policy only decides whether a parsed destination
// should be delivered. Keep broadcast and unicast acceptance ahead of the
// multicast-enable check to preserve the existing receive contract.
class EthernetRxFilterPolicy {
public:
    static bool accepts(const uint8_t *address,
                        bool enabled,
                        bool acceptAllMulticast,
                        const uint8_t *subscriptions,
                        uint32_t subscriptionCount)
    {
        if (!(address[0] & 1))
            return true;

        bool broadcast = true;
        for (uint32_t i = 0; i < 6; ++i) {
            if (address[i] != 0xff) {
                broadcast = false;
                break;
            }
        }
        if (broadcast)
            return true;
        if (!enabled)
            return false;
        if (acceptAllMulticast)
            return true;

        for (uint32_t entry = 0; entry < subscriptionCount; ++entry) {
            bool equal = true;
            for (uint32_t octet = 0; octet < 6; ++octet) {
                if (address[octet] != subscriptions[entry * 6 + octet]) {
                    equal = false;
                    break;
                }
            }
            if (equal)
                return true;
        }
        return false;
    }
};

// Tracks the two independent enable intents that gate Ethernet presentation.
// Interface enable/disable callbacks and user Wi-Fi controls update different
// inputs; the effective state is their conjunction. Side effects (scan cancel,
// disconnect, queue and link changes) remain owned by the IOKit controller.
// Pure admission rule for publishing Ethernet carrier. The controller still
// performs queue, RX, and IONetwork link-status side effects after this check.
class EthernetLinkPolicy {
public:
    static constexpr bool admitted(bool requestedUp,
                                   bool networkEnabled,
                                   bool cancelRequested,
                                   bool runtimeActive,
                                   bool disconnectInProgress)
    {
        return requestedUp && networkEnabled && !cancelRequested && runtimeActive && !disconnectInProgress;
    }
};

// Owns only the published carrier state. A requested transition reports
// whether the state changed; callers must still perform down-path cleanup
// before consulting that result, because repeated down requests are meaningful.
class EthernetLinkState {
public:
    bool transition(bool requestedUp)
    {
        if (_up == requestedUp)
            return false;
        _up = requestedUp;
        return true;
    }

    bool isUp() const { return _up; }

private:
    bool _up = false;
};

class EthernetInterfaceLifecycle {
public:
    bool setIntent(bool enabled, bool userIntent)
    {
        bool &input = userIntent ? _wifiEnabled : _interfaceEnabled;
        if (input == enabled)
            return false;
        input = enabled;
        return true;
    }

    bool interfaceEnabled() const { return _interfaceEnabled; }
    bool wifiEnabled() const { return _wifiEnabled; }
    bool networkEnabled() const { return _interfaceEnabled && _wifiEnabled; }

private:
    bool _interfaceEnabled = false;
    bool _wifiEnabled = true;
};

class EthernetAdapterLease {
public:
    explicit EthernetAdapterLease(AdapterOwnership &ownership) : _ownership(ownership) {}

    bool activate()
    {
        if (_active)
            return _ownership.owner() == AdapterKind::Ethernet;
        if (!_ownership.claim(AdapterKind::Ethernet))
            return false;
        _active = true;
        return true;
    }

    bool deactivate()
    {
        if (!_active)
            return true;
        if (!_ownership.release(AdapterKind::Ethernet)) {
            // The registry no longer belongs to us; discard the stale local
            // lease but report the invariant violation to the caller.
            _active = false;
            return false;
        }
        _active = false;
        return true;
    }

    bool active() const { return _active; }

private:
    AdapterOwnership &_ownership;
    bool _active = false;
};

// Ethernet-side batching bookkeeping for packets already accepted by the
// RX path. This object owns no packets, mbufs, locks, queues, or IOKit objects.
// The controller serializes calls from its runtime worker and performs the
// actual inputPacket()/flushInputQueue() operations.
class EthernetRxDeliveryState {
public:
    void setBatchEnabled(bool enabled) { _batchEnabled = enabled; }
    bool batchEnabled() const { return _batchEnabled; }

    // Called only after inputPacket() has accepted a packet for queued delivery.
    // Returns true when the caller should flush at the configured batch limit.
    bool noteQueuedPacket(uint32_t batchLimit)
    {
        if (!_batchEnabled)
            return false;
        ++_queued;
        return _queued >= batchLimit;
    }

    uint32_t takeQueuedForFlush()
    {
        const uint32_t queued = _queued;
        _queued = 0;
        return queued;
    }

    uint32_t queued() const { return _queued; }

private:
    bool _batchEnabled = false;
    uint32_t _queued = 0;
};

// Composition facade for the currently selected Ethernet presentation. It
// references the physical device's shared ownership registry and groups
// Ethernet-local lease and lifecycle state, while leaving IOKit callbacks and
// all hardware/runtime side effects
// in Ath10kPCIDevice. It is not independently switchable or thread-safe.
template <typename Packet = void *, uint32_t ReserveCapacity = 256>
class EthernetAdapter {
public:
    explicit EthernetAdapter(AdapterOwnership &ownership) : _ownership(ownership), _lease(_ownership) {}

    bool activate() { return _lease.activate(); }
    bool deactivate() { return _lease.deactivate(); }
    bool active() const { return _lease.active(); }
    AdapterKind owner() const { return _ownership.owner(); }

    // Called only after attachInterface() succeeds. Ownership is acquired
    // exactly once for the attached interface; a conflicting adapter leaves
    // this facade detached so the controller can roll the IOKit attach back.
    bool interfaceDidAttach()
    {
        if (_interfaceAttached)
            return _lease.active();
        if (!_lease.activate())
            return false;
        _interfaceAttached = true;
        return true;
    }

    // Called when teardown starts, before detachInterface(). Repeated calls
    // are safe (stop/free paths may overlap), and no other adapter's lease is
    // ever released by this facade.
    bool interfaceWillDetach()
    {
        if (!_interfaceAttached)
            return !_lease.active() ? true : _lease.deactivate();
        _interfaceAttached = false;
        return _lease.deactivate();
    }

    bool interfaceAttached() const { return _interfaceAttached; }

    bool setEnableIntent(bool enabled, bool userIntent)
    {
        return _interfaceLifecycle.setIntent(enabled, userIntent);
    }
    bool interfaceEnabled() const { return _interfaceLifecycle.interfaceEnabled(); }
    bool wifiEnabled() const { return _interfaceLifecycle.wifiEnabled(); }
    bool networkEnabled() const { return _interfaceLifecycle.networkEnabled(); }

    bool transitionLink(bool requestedUp)
    {
        return _linkState.transition(requestedUp);
    }
    bool linkUp() const { return _linkState.isUp(); }

    void setRXBatchEnabled(bool enabled) { _rxDelivery.setBatchEnabled(enabled); }
    bool rxBatchEnabled() const { return _rxDelivery.batchEnabled(); }
    bool noteRXPacketQueued(uint32_t batchLimit) { return _rxDelivery.noteQueuedPacket(batchLimit); }
    uint32_t takeRXQueuedForFlush() { return _rxDelivery.takeQueuedForFlush(); }
    uint32_t rxQueued() const { return _rxDelivery.queued(); }


private:
    AdapterOwnership &_ownership;
    EthernetAdapterLease _lease;
    EthernetInterfaceLifecycle _interfaceLifecycle {};
    EthernetLinkState _linkState {};
    EthernetRxDeliveryState _rxDelivery {};
    bool _interfaceAttached = false;
};
} // namespace Ath10kNetwork
