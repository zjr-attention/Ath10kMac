#include <cassert>
#include <cstring>
#include <cstdint>
#include "Ath10kPower.hpp"
#include "Ath10kPMTrace.hpp"
// Extracted production methods may contain ATH10K_LOG_RAW_AT; this header
// resolves Ath10k::LogLevel and compiles the macros to no-ops on host.
#include "Ath10kDebug.hpp"
using IOReturn = int;
using vm_size_t = unsigned long;
constexpr int kIOReturnBadArgument = 1, kIOReturnSuccess = 0, kIOReturnNotReady = 2, kIOReturnError = 3;
constexpr unsigned kIOMessageSystemWillSleep = 1, kIOMessageSystemHasPoweredOn = 2, kIOMessageSystemWillNotSleep = 3, kIOMessageSystemCapabilityChange = 4, kIOMessageSystemWillPowerOn = 5, kIOMessageCanSystemSleep = 6;
constexpr unsigned kIOPMSystemCapabilityCPU = 1, kIOPMSystemCapabilityWillChange = 1, kIOPMSystemCapabilityDidChange = 2;
struct IOPMSystemCapabilityChangeParameters {
    uint32_t notifyRef = 0, maxWaitForReply = 0, changeFlags = 0, reserved = 0, fromCapabilities = 0, toCapabilities = 0, reserved2[4] {};
};
static UInt32 OSIncrementAtomic(volatile UInt32 *p) { return (*p)++; }
class Ath10kPCIDevice;
using OSObject = Ath10kPCIDevice;
using IOService = Ath10kPCIDevice;
#define OSDynamicCast(type, p) (p)
static bool OSCompareAndSwap(UInt32 old, UInt32 next, volatile UInt32 *address)
{
    if (*address != old)
        return false;
    *address = next;
    return true;
}
struct IONotifier {
    bool removed = false;
    void remove() { removed = true; }
};
static IONotifier notifier;
static bool registrationFail = false;
static unsigned registrations = 0;
using Handler = IOReturn (*)(void *, void *, UInt32, IOService *, void *, vm_size_t);
static IONotifier *registerPrioritySleepWakeInterest(Handler, void *, void *)
{
    ++registrations;
    return registrationFail ? nullptr : &notifier;
}
struct IOPowerStateChangeNotification {
    void *powerRef = nullptr;
    unsigned long returnValue = 123;
};
static void *acked = nullptr;
static void acknowledgeSleepWakeNotification(void *ref) { acked = ref; }
struct Gate {
    bool inside = false, fail = false;
    template <class F>
    int runAction(F fn, Ath10kPCIDevice *d, void *p)
    {
        if (fail)
            return kIOReturnNotReady;
        inside = true;
        int r = fn(d, p, nullptr, nullptr, nullptr);
        inside = false;
        return r;
    }
};
class Ath10kPCIDevice {
public:
    Ath10k::PMTrace trace;
    void pmTraceEvent(Ath10k::PMTraceEvent event, UInt32 a = 0, UInt32 b = 0, UInt32 c = 0) { trace.add(0, event, a, b, c); }
    Gate loop;
    Gate *_wmiWorkLoop = &loop;
    bool _pmStopping = false, _pmTeardownSafe = false;
    Ath10k::PowerState _power {};
    volatile UInt32 _powerIOBlock = 0, _powerRawNotifications = 0;
    IONotifier *_powerNotifier = nullptr;
    bool _systemSuspended = false, _dmaQuarantine = false;
    Ath10kPCIDevice *_pci = this;
    struct {
        bool active = true;
        const char *status = "active";
    } _wmiLive;
    unsigned resets = 0, published = 0;
    bool resetQuarantines = false, pciPowered = true, canIsolate = true;
    unsigned isolations = 0;
    bool stopDMAForRelease(bool force)
    {
        assert(force && loop.inside && pciPowered);
        ++isolations;
        return canIsolate;
    }
    bool preparePowerNotifications();
    void releasePowerNotifications();
    bool powerIOBlocked();
    bool powerRestartAllowed();
    IOReturn requestPowerEvent(Ath10k::PowerEvent);
    void publishPowerState();
    static IOReturn controlPowerState(OSObject *, void *, void *, void *, void *);
    static IOReturn generalPowerObserver(void *, void *, UInt32, IOService *, void *, vm_size_t);
    static IOReturn powerNotification(void *, void *, UInt32, IOService *, void *, vm_size_t);
    template <class... T>
    void setProperty(T...) { }
    void publishWMIRuntimeProperties() { ++published; }
    void endWMIRuntime(const char *reason)
    {
        assert(loop.inside && powerIOBlocked());
        if (!_wmiLive.active)
            return;
        assert(pciPowered);
        ++resets;
        _wmiLive.active = false;
        _wmiLive.status = reason;
        if (resetQuarantines)
            _dmaQuarantine = true;
    }
};
#include "power_methods.inc"
#include "pm_observer_method.inc"
int main()
{
    using Ath10k::PowerEvent;
    // The independent root observer must not dispatch or change another client's ACK.
    Ath10kPCIDevice observed;
    IOPowerStateChangeNotification observerNote;
    observerNote.returnValue = 123;
    assert(observed.generalPowerObserver(&observed, nullptr, kIOMessageSystemWillSleep, nullptr, &observerNote, sizeof(observerNote)) == 0);
    assert(observed.generalPowerObserver(&observed, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0) == 0);
    assert(observed.trace.generalCalls == 2 && observed.trace.priorityCalls == 0 && observerNote.returnValue == 123);
    observed.trace.add(0, Ath10k::PMTraceEvent::GeneralRoot, 0xe0000270u);
    observed.trace.add(0, Ath10k::PMTraceEvent::GeneralRoot, 0xe0000280u);
    observed.trace.add(0, Ath10k::PMTraceEvent::GeneralRoot, 0xe0000320u);
    observed.trace.add(0, Ath10k::PMTraceEvent::GeneralRoot, 0xe0000300u);
    assert(observed.trace.generalCanSleep == 1 && observed.trace.generalWillSleep == 1);
    assert(observed.trace.generalWillPowerOn == 1 && observed.trace.generalPoweredOn == 1);
    assert(!observed.powerIOBlocked() && !observed.resets && !observed.isolations && !observed._power.sleeps);
    assert(observed.generalPowerObserver(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0) == kIOReturnBadArgument);
    Ath10kPCIDevice d;
    assert(d.preparePowerNotifications() && registrations == 1);
    assert(d.preparePowerNotifications() && registrations == 1);
    // Priority root notice quiesces while PCI is still on, before acknowledging.
    IOPowerStateChangeNotification note;
    note.powerRef = &d;
    assert(d.powerNotification(&d, nullptr, kIOMessageSystemWillSleep, nullptr, &note, sizeof(note)) == 0);
    assert(note.returnValue == 0 && acked == &d && d.resets == 1 && d.powerIOBlocked());
    d.trace.add(0, Ath10k::PMTraceEvent::PriorityRoot, 0xe0000270u);
    d.trace.add(0, Ath10k::PMTraceEvent::PriorityRoot, 0xe0000280u);
    d.trace.add(0, Ath10k::PMTraceEvent::PriorityRoot, 0xe0000320u);
    assert(d.trace.priorityCanSleep == 1 && d.trace.priorityWillSleep == 1);
    assert(d.trace.priorityWillPowerOn == 1 && d.trace.powerDispatchCalls == 1 && d.trace.powerDispatchSuccess == 1);
    IOPowerStateChangeNotification shortNote;
    shortNote.returnValue = 77;
    assert(d.powerNotification(&d, nullptr, kIOMessageSystemWillSleep, nullptr, &shortNote, 1) == 0);
    assert(shortNote.returnValue == 77); // undersized payload must not be written
    d.pciPowered = false;
    d.requestPowerEvent(PowerEvent::DeviceOff);
    d.requestPowerEvent(PowerEvent::DeviceOff);
    assert(d.resets == 1 && d._power.sleeps == 1 && d._systemSuspended);
    assert(d._power.deviceOffEvents == 2 && d._power.deviceOnEvents == 0);
    // DeviceOn can occur before SystemHasPoweredOn; it must not permit recovery.
    d.pciPowered = true;
    d.requestPowerEvent(PowerEvent::DeviceOn);
    assert(d._systemSuspended && d._power.needsRestart && d.powerIOBlocked() && !d.powerRestartAllowed());
    assert(d._power.deviceOnEvents == 1);
    d.powerNotification(&d, nullptr, kIOMessageSystemWillPowerOn, nullptr, nullptr, 0);
    assert(d._systemSuspended && d._power.wakes == 0 && d.powerIOBlocked());
    assert(d.trace.priorityCalls == 6 && d.trace.priorityWillPowerOn == 1);
    d.powerNotification(&d, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    assert(!d._systemSuspended && d._power.wakes == 1 && !d._wmiLive.active && d.powerIOBlocked() && d.powerRestartAllowed());
    assert(!strcmp(d._wmiLive.status, "wake-restart-required"));
    d.powerNotification(&d, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    assert(d._power.wakes == 1 && d.resets == 1);
    d.releasePowerNotifications();
    assert(notifier.removed && !d._powerNotifier);
    d.releasePowerNotifications();
    // A second sleep before the app completed rematching blocks Restart again.
    d.requestPowerEvent(PowerEvent::SystemSleep);
    assert(d._systemSuspended && !d.powerRestartAllowed() && d._power.sleeps == 2 && d.resets == 1);
    // DeviceOff may be the first notice; later root notice must not access PCI.
    Ath10kPCIDevice deviceFirst;
    deviceFirst.requestPowerEvent(PowerEvent::DeviceOff);
    deviceFirst.pciPowered = false;
    deviceFirst.requestPowerEvent(PowerEvent::SystemSleep);
    assert(deviceFirst.resets == 1 && deviceFirst._systemSuspended);
    // Root wake before the device returns also stays blocked until both are on.
    Ath10kPCIDevice late;
    late.requestPowerEvent(PowerEvent::SystemSleep);
    late.requestPowerEvent(PowerEvent::DeviceOff);
    late.requestPowerEvent(PowerEvent::SystemWake);
    assert(late._systemSuspended);
    late.requestPowerEvent(PowerEvent::DeviceOn);
    assert(!late._systemSuspended && late.powerIOBlocked() && late.resets == 1);
    // Cancelled sleep after quiescence still needs a clean boot, not old DMA.
    Ath10kPCIDevice cancel;
    cancel.requestPowerEvent(PowerEvent::SystemSleep);
    cancel.requestPowerEvent(PowerEvent::SleepCancelled);
    assert(!cancel._systemSuspended && cancel._power.needsRestart && cancel.powerIOBlocked());
    // Initial DeviceOn and unsolicited wake never stop a running connection.
    Ath10kPCIDevice initial;
    initial.requestPowerEvent(PowerEvent::DeviceOn);
    initial.requestPowerEvent(PowerEvent::SystemWake);
    initial.requestPowerEvent(PowerEvent::SleepCancelled);
    assert(initial._wmiLive.active && !initial.resets && !initial.powerIOBlocked() && !initial._power.needsRestart);
    // Ambiguous DMA ownership remains a blocker after wake.
    Ath10kPCIDevice fail;
    fail.resetQuarantines = true;
    assert(fail.requestPowerEvent(PowerEvent::SystemSleep) == kIOReturnError);
    fail.requestPowerEvent(PowerEvent::SystemWake);
    assert(fail._dmaQuarantine && fail.powerIOBlocked() && !strcmp(fail._power.status, "wake-power-transition-failed"));
    // Failed isolation/dispatch does not acknowledge success or permit wake restart.
    Ath10kPCIDevice unsafe;
    unsafe.resetQuarantines = true;
    unsafe.canIsolate = false;
    acked = nullptr;
    note.powerRef = &unsafe;
    note.returnValue = 0;
    assert(unsafe.powerNotification(&unsafe, nullptr, kIOMessageSystemWillSleep, nullptr, &note, sizeof(note)) == 0);
    assert(!acked && note.returnValue == Ath10k::kPowerFailureAckTimeoutUS && !unsafe._power.dmaIsolated);
    unsafe.pciPowered = false;
    assert(unsafe.requestPowerEvent(PowerEvent::DeviceOff) == kIOReturnError && unsafe.isolations == 1);
    unsafe.pciPowered = true;
    unsafe.requestPowerEvent(PowerEvent::DeviceOn);
    unsafe.requestPowerEvent(PowerEvent::SystemWake);
    assert(unsafe.powerIOBlocked() && !unsafe.powerRestartAllowed() && unsafe._dmaQuarantine);
    Ath10kPCIDevice dispatch;
    dispatch.loop.fail = true;
    acked = nullptr;
    note.powerRef = &dispatch;
    assert(dispatch.powerNotification(&dispatch, nullptr, kIOMessageSystemWillSleep, nullptr, &note, sizeof(note)) == 0);
    assert(!acked && dispatch.powerIOBlocked() && !dispatch.resets && note.returnValue == Ath10k::kPowerFailureAckTimeoutUS);
    assert(dispatch.trace.powerDispatchCalls == 1 && dispatch.trace.powerDispatchFailures == 1);
    dispatch.loop.fail = false;
    dispatch.requestPowerEvent(PowerEvent::SystemWake);
    assert(dispatch.powerIOBlocked() && !dispatch.powerRestartAllowed() && dispatch._dmaQuarantine);
    Ath10kPCIDevice missing;
    missing._wmiWorkLoop = nullptr;
    assert(missing.requestPowerEvent(PowerEvent::DeviceOff) == kIOReturnNotReady && missing.powerIOBlocked());
    // Startup and display-only capability changes never perform hardware I/O.
    Ath10kPCIDevice cap;
    IOPMSystemCapabilityChangeParameters change {};
    auto notify = [&](unsigned flags, unsigned from, unsigned to) {
        change.changeFlags = flags;
        change.fromCapabilities = from;
        change.toCapabilities = to;
        change.maxWaitForReply = 99;
        assert(cap.powerNotification(&cap, nullptr, kIOMessageSystemCapabilityChange, nullptr, &change, sizeof(change)) == 0);
        assert(change.maxWaitForReply == 0);
    };
    notify(2, 0, 3);
    notify(1, 3, 1);
    notify(2, 3, 1);
    assert(cap._powerRawNotifications == 3 && !cap.resets && !cap.powerIOBlocked());
    assert(cap.trace.priorityCalls == 3 && cap.trace.generalCalls == 0 && cap.trace.sequence == 8);
    for (unsigned i = 0; i < 3; ++i) cap.trace.add(0, Ath10k::PMTraceEvent::PriorityRoot, 0xe0000340u);
    assert(cap.trace.priorityCapability == 3 && cap.trace.priorityWillSleep == 0);
    assert(cap._power.deviceOnEvents == 0 && cap._power.deviceOffEvents == 0);
    assert(cap.powerNotification(&cap, nullptr, kIOMessageSystemCapabilityChange, nullptr, &change, 1) == 0);
    assert(!cap.resets);
    notify(1, 1, 0);
    assert(cap._power.capabilitySleeping && cap._power.sleeps == 1 && cap.resets == 1 && cap.powerIOBlocked());
    cap.requestPowerEvent(PowerEvent::SystemSleep);
    cap.requestPowerEvent(PowerEvent::DeviceOff);
    cap.pciPowered = false;
    notify(2, 1, 0);
    assert(cap.resets == 1 && cap.isolations == 1);
    cap.pciPowered = true;
    cap.requestPowerEvent(PowerEvent::DeviceOn);
    cap.requestPowerEvent(PowerEvent::SystemWake);
    assert(cap._systemSuspended && !cap.powerRestartAllowed());
    notify(1, 0, 1);
    assert(cap._systemSuspended);
    notify(2, 0, 1);
    assert(!cap._systemSuspended && cap._power.wakes == 1 && cap.powerRestartAllowed());
    notify(2, 0, 3);
    assert(cap._power.wakes == 1 && cap.resets == 1);
    // Capability-only isolation failure remains blocked and cannot restart.
    Ath10kPCIDevice capFail;
    capFail.canIsolate = false;
    change.changeFlags = 1;
    change.fromCapabilities = 1;
    change.toCapabilities = 0;
    capFail.powerNotification(&capFail, nullptr, kIOMessageSystemCapabilityChange, nullptr, &change, sizeof(change));
    change.changeFlags = 2;
    change.fromCapabilities = 0;
    change.toCapabilities = 1;
    capFail.powerNotification(&capFail, nullptr, kIOMessageSystemCapabilityChange, nullptr, &change, sizeof(change));
    assert(capFail._dmaQuarantine && !capFail.powerRestartAllowed());
    Ath10kPCIDevice capDispatch;
    capDispatch.loop.fail = true;
    change.changeFlags = 1;
    change.fromCapabilities = 1;
    change.toCapabilities = 0;
    capDispatch.powerNotification(&capDispatch, nullptr, kIOMessageSystemCapabilityChange, nullptr, &change, sizeof(change));
    assert(capDispatch.powerIOBlocked() && !capDispatch.powerRestartAllowed() && capDispatch.resets == 0);
    capDispatch.loop.fail = false;
    change.changeFlags = 2;
    change.fromCapabilities = 0;
    change.toCapabilities = 1;
    capDispatch.powerNotification(&capDispatch, nullptr, kIOMessageSystemCapabilityChange, nullptr, &change, sizeof(change));
    assert(capDispatch._dmaQuarantine && !capDispatch.powerRestartAllowed());
    registrationFail = true;
    Ath10kPCIDevice alloc;
    assert(!alloc.preparePowerNotifications() && !alloc._powerNotifier);
}
