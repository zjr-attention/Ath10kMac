#include "Ath10kDebug.hpp"
#include "Ath10kPCIDevice.hpp"
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/OSAtomic.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>

bool Ath10kPCIDevice::preparePowerNotifications()
{
    if (_powerNotifier)
        return true;
    ATH10K_DIAG_PROP("Ath10kPowerRawNotificationCount", static_cast<UInt32>(0), 32);
    _powerNotifier = registerPrioritySleepWakeInterest(powerNotification, this, nullptr);
    return _powerNotifier != nullptr;
}
void Ath10kPCIDevice::releasePowerNotifications()
{
    // remove() synchronizes with outstanding handlers. Detach before PMstop,
    // work-loop release or PCI unmap; no callback may reach a freed provider.
    if (_powerNotifier) {
        _powerNotifier->remove();
        _powerNotifier = nullptr;
    }
}
bool Ath10kPCIDevice::powerIOBlocked()
{
    // Atomic load with the OSAtomic barrier, including polling-only builds.
    return !OSCompareAndSwap(0, 0, &_powerIOBlock);
}
bool Ath10kPCIDevice::powerRestartAllowed()
{
    return OSCompareAndSwap(2, 2, &_powerIOBlock);
}
void Ath10kPCIDevice::publishPowerState()
{
#if ATH10K_DIAGNOSTICS
    setProperty("Ath10kPowerNotificationRegistered", _powerNotifier != nullptr);
    setProperty("Ath10kPowerIOBlocked", powerIOBlocked());
    setProperty("Ath10kPowerSystemSuspended", _systemSuspended);
    setProperty("Ath10kPowerDeviceOn", _power.deviceOn);
    setProperty("Ath10kPowerRootSleeping", _power.rootSleeping);
    setProperty("Ath10kPowerCapabilitySleeping", _power.capabilitySleeping);
    setProperty("Ath10kPowerRestartRequired", _power.needsRestart);
    setProperty("Ath10kPowerDMAIsolated", _power.dmaIsolated);
    setProperty("Ath10kPowerSleepCount", _power.sleeps, 32);
    setProperty("Ath10kPowerWakeCount", _power.wakes, 32);
    setProperty("Ath10kPowerNotificationCount", _power.notifications, 32);
    setProperty("Ath10kPowerDeviceOffEvents", _power.deviceOffEvents, 32);
    setProperty("Ath10kPowerDeviceOnEvents", _power.deviceOnEvents, 32);
    setProperty("Ath10kPowerStatus", _power.status);
    // Keep the wake handoff visible on the PCI provider. That object survives
    // the driver terminate/rematch cycle, unlike this service's properties.
    if (_pci && _power.needsRestart) {
        _pci->setProperty("Ath10kRecoveryPhase", _power.status);
        _pci->setProperty("Ath10kRecoverySleepCount", _power.sleeps, 32);
        _pci->setProperty("Ath10kRecoveryWakeCount", _power.wakes, 32);
        _pci->setProperty("Ath10kRecoveryDeviceOffEvents", _power.deviceOffEvents, 32);
        _pci->setProperty("Ath10kRecoveryDeviceOnEvents", _power.deviceOnEvents, 32);
        _pci->setProperty("Ath10kRecoveryPowerStatus", _power.status);
    }
#endif // ATH10K_DIAGNOSTICS
}
IOReturn Ath10kPCIDevice::requestPowerEvent(Ath10k::PowerEvent event)
{
    if (event == Ath10k::PowerEvent::SystemSleep || event == Ath10k::PowerEvent::CapabilitySleep || event == Ath10k::PowerEvent::DeviceOff) {
        OSCompareAndSwap(0, 1, &_powerIOBlock);
        OSCompareAndSwap(2, 1, &_powerIOBlock);
    }
    // Block new filter/timer/output work before waiting for the hardware gate.
    // The priority root notification does not return until existing work and
    // verified IRQ/reset quiescence finish, while PCI is still powered.
    pmTraceEvent(Ath10k::PMTraceEvent::PowerDispatchEnter, static_cast<UInt32>(event));
    const IOReturn result = _wmiWorkLoop ? _wmiWorkLoop->runAction(controlPowerState, this,
                                                                   reinterpret_cast<void *>(static_cast<uintptr_t>(event)))
                                         : kIOReturnNotReady;
    pmTraceEvent(Ath10k::PMTraceEvent::PowerDispatchReturn, static_cast<UInt32>(result));
    if (result != kIOReturnSuccess) {
        // Latch a failed transition. A later wake must not clear the block
        // and resume the old runtime. Do not touch MMIO outside the gate.
        if (event == Ath10k::PowerEvent::SystemSleep || event == Ath10k::PowerEvent::CapabilitySleep || event == Ath10k::PowerEvent::DeviceOff)
            OSCompareAndSwap(1, 3, &_powerIOBlock);
        ATH10K_DIAG_PROP("Ath10kPowerLastEventFailure", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
        if (_pci) {
            ATH10K_DIAG_PROP_AT(*_pci, "Ath10kRecoveryPowerFailureEvent", static_cast<UInt32>(event), 32);
            ATH10K_DIAG_PROP_AT(*_pci, "Ath10kRecoveryPowerFailureResult", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
        }
        ATH10K_LOG_ERROR("power", "event-dispatch-failed event=%u result=0x%x power-block=%u",
                         static_cast<UInt32>(event), static_cast<unsigned>(result), powerIOBlocked());
    }
    return result;
}
IOReturn Ath10kPCIDevice::controlPowerState(OSObject *owner, void *argument, void *, void *, void *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self)
        return kIOReturnBadArgument;
    const auto event = static_cast<Ath10k::PowerEvent>(reinterpret_cast<uintptr_t>(argument));
    if (self->_pmStopping)
        return self->_pmTeardownSafe ? kIOReturnSuccess : kIOReturnError;
    auto &p = self->_power;
    if (event == Ath10k::PowerEvent::SystemSleep) {
        ++p.notifications;
        p.rootSleeping = true;
    } else if (event == Ath10k::PowerEvent::CapabilitySleep) {
        ++p.notifications;
        p.capabilitySleeping = true;
        p.rootSleeping = true;
    } else if (event == Ath10k::PowerEvent::DeviceOff) {
        ++p.deviceOffEvents;
        p.deviceOn = false;
    } else if (event == Ath10k::PowerEvent::DeviceOn) {
        ++p.deviceOnEvents;
        p.deviceOn = true;
    } else if (event == Ath10k::PowerEvent::CapabilityWake || event == Ath10k::PowerEvent::SleepCancelled) {
        ++p.notifications;
        p.capabilitySleeping = false;
        p.rootSleeping = false;
    } else if (event == Ath10k::PowerEvent::SystemWake) {
        ++p.notifications;
        // Do not authorize a restart before an observed CPU-loss transition ends.
        if (!p.capabilitySleeping)
            p.rootSleeping = false;
    } else
        return kIOReturnBadArgument;
    const bool suspended = p.rootSleeping || !p.deviceOn;
    if (suspended) {
        const bool first = !self->_systemSuspended;
        if (first)
            ++p.sleeps;
        self->_systemSuspended = true;
        p.needsRestart = true;
        OSCompareAndSwap(2, 1, &self->_powerIOBlock);
        if (first) {
            self->endWMIRuntime("suspended-awaiting-wake");
            // Reset failure is not proof of DMA isolation. Reuse the
            // existing PCI bus-master disable/readback fallback under gate.
            // A second PM notification may arrive after PCI is powered off.
            p.dmaIsolated = self->stopDMAForRelease(true);
            if (!p.dmaIsolated)
                OSCompareAndSwap(1, 3, &self->_powerIOBlock);
        }
        p.status = !p.dmaIsolated ? "suspended-dma-isolation-failed" : (self->_dmaQuarantine ? "suspended-dma-quarantined" : "suspended-quiesced");
    } else {
        if (self->_systemSuspended)
            ++p.wakes;
        self->_systemSuspended = false;
        // Do not re-arm old CE rings or reuse security state after PCI sleep.
        // The existing app Restart operation performs full stop/rematch/boot.
        // Keep I/O blocked until that new driver instance is ready.
        if (OSCompareAndSwap(3, 3, &self->_powerIOBlock)) {
            p.needsRestart = true;
            self->_dmaQuarantine = true;
            // Both power indications are on; stop any runtime that survived
            // a failed dispatch, without ever authorizing a rematch.
            self->endWMIRuntime("wake-power-transition-failed");
            p.status = "wake-power-transition-failed";
            self->_wmiLive.status = p.status;
        } else if (p.needsRestart) {
            OSCompareAndSwap(1, 2, &self->_powerIOBlock);
            p.status = self->_dmaQuarantine ? "wake-dma-quarantined" : "wake-restart-required";
            self->_wmiLive.status = p.status;
        } else {
            OSCompareAndSwap(1, 0, &self->_powerIOBlock);
            p.status = "active";
        }
    }
    self->publishPowerState();
    self->publishWMIRuntimeProperties();
    ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: POWER event=%u suspended=%s device-on=%s root-sleep=%s restart=%s status=%s\n",
                             static_cast<UInt32>(event), self->_systemSuspended ? "yes" : "no", p.deviceOn ? "yes" : "no",
                             p.rootSleeping ? "yes" : "no", p.needsRestart ? "yes" : "no", p.status);
    return suspended && (!p.dmaIsolated || self->_dmaQuarantine) ? kIOReturnError : kIOReturnSuccess;
}
IOReturn Ath10kPCIDevice::powerNotification(void *target, void *, UInt32 message,
                                            IOService *, void *argument, vm_size_t argumentSize)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, static_cast<OSObject *>(target));
    if (!self)
        return kIOReturnBadArgument;
    self->pmTraceEvent(Ath10k::PMTraceEvent::PriorityRoot, message, static_cast<UInt32>(argumentSize));
    // Count raw notifications, even those which do not represent sleep/wake.
    // Root-domain callbacks must not take the hardware gate for graphics/audio changes.
#if ATH10K_DIAGNOSTICS
    const UInt32 count = static_cast<UInt32>(OSIncrementAtomic(&self->_powerRawNotifications)) + 1u;
    self->setProperty("Ath10kPowerRawNotificationCount", count, 32);
    // IOKit message IDs have the high bit set. Store as zero-extended 64-bit
    // so ioreg does not print the sign-extended 32-bit value.
    self->setProperty("Ath10kPowerLastNotification", static_cast<UInt64>(message), 64);
#endif
    if (message == kIOMessageSystemCapabilityChange) {
        if (!argument || argumentSize < sizeof(IOPMSystemCapabilityChangeParameters)) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: POWER invalid capability notification size=%lu\n", static_cast<unsigned long>(argumentSize));
            return kIOReturnSuccess;
        }
        auto *note = static_cast<IOPMSystemCapabilityChangeParameters *>(argument);
        self->pmTraceEvent(Ath10k::PMTraceEvent::PriorityCapability, note->changeFlags, note->fromCapabilities, note->toCapabilities);
        // This callback completes synchronously. No deferred ACK is scheduled.
        note->maxWaitForReply = 0;
        const bool hadCPU = (note->fromCapabilities & kIOPMSystemCapabilityCPU) != 0;
        const bool hasCPU = (note->toCapabilities & kIOPMSystemCapabilityCPU) != 0;
        ATH10K_DIAG_PROP_AT(*self, "Ath10kPowerCapabilityFrom", note->fromCapabilities, 32);
        ATH10K_DIAG_PROP_AT(*self, "Ath10kPowerCapabilityTo", note->toCapabilities, 32);
        ATH10K_DIAG_PROP_AT(*self, "Ath10kPowerCapabilityFlags", note->changeFlags, 32);
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: POWER capability flags=0x%x from=0x%x to=0x%x\n", note->changeFlags, note->fromCapabilities, note->toCapabilities);
        if (note->changeFlags == kIOPMSystemCapabilityWillChange && hadCPU && !hasCPU) {
            const IOReturn result = self->requestPowerEvent(Ath10k::PowerEvent::CapabilitySleep);
            ATH10K_DIAG_PROP_AT(*self, "Ath10kPowerLastCapabilityResult", static_cast<UInt32>(result), 32);
        } else if (note->changeFlags == kIOPMSystemCapabilityDidChange && !hadCPU && hasCPU) {
            const IOReturn result = self->requestPowerEvent(Ath10k::PowerEvent::CapabilityWake);
            ATH10K_DIAG_PROP_AT(*self, "Ath10kPowerLastCapabilityResult", static_cast<UInt32>(result), 32);
        }
        return kIOReturnSuccess;
    }
    if (message == kIOMessageSystemWillSleep) {
        const IOReturn result = self->requestPowerEvent(Ath10k::PowerEvent::SystemSleep);
        // Never dereference an untrusted/truncated notification payload.
        auto *note = (argument && argumentSize >= sizeof(IOPowerStateChangeNotification))
                         ? static_cast<IOPowerStateChangeNotification *>(argument) : nullptr;
        if (argument && !note)
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: POWER invalid sleep notification size=%lu\n", static_cast<unsigned long>(argumentSize));
        if (note) {
            if (result == kIOReturnSuccess) {
                note->returnValue = 0;
                acknowledgeSleepWakeNotification(note->powerRef);
            } else
                note->returnValue = Ath10k::kPowerFailureAckTimeoutUS;
        }
        // Returning an IOReturn error would be treated as no interested
        // client by the root domain. On failure request a bounded timeout,
        // with I/O latched off; this is not a veto of forced sleep.
    } else if (message == kIOMessageSystemWillPowerOn) {
        // Diagnostic-only phase: hardware recovery waits for HasPoweredOn and
        // the device's own DeviceOn transition. Never resume DMA at this stage.
    } else if (message == kIOMessageSystemHasPoweredOn)
        self->requestPowerEvent(Ath10k::PowerEvent::SystemWake);
    else if (message == kIOMessageSystemWillNotSleep)
        self->requestPowerEvent(Ath10k::PowerEvent::SleepCancelled);
    return kIOReturnSuccess;
}

// B.3a diagnostics. No hardware gate, MMIO, DMA or runtime state changes here.
// Use a separate interested IOService so we do not replace or deregister any
// interest the network superclass may already have registered on this provider.
class Ath10kPMProviderObserver : public IOService {
OSDeclareDefaultStructors(Ath10kPMProviderObserver) public : Ath10kPCIDevice *owner = nullptr; // owner outlives synchronous deregistration
    IOReturn powerStateWillChangeTo(IOPMPowerFlags flags, unsigned long state, IOService *) override
    {
        if (owner)
            owner->pmTraceEvent(Ath10k::PMTraceEvent::ProviderWill, static_cast<UInt32>(state), static_cast<UInt32>(flags));
        return kIOPMAckImplied;
    }
    IOReturn powerStateDidChangeTo(IOPMPowerFlags flags, unsigned long state, IOService *) override
    {
        if (owner)
            owner->pmTraceEvent(Ath10k::PMTraceEvent::ProviderDid, static_cast<UInt32>(state), static_cast<UInt32>(flags));
        return kIOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(Ath10kPMProviderObserver, IOService)

    bool Ath10kPCIDevice::pmPropertyPresent(IOService *service)
{
    if (!service)
        return false;
    OSObject *property = service->copyProperty("IOPowerManagement");
    if (!property)
        return false;
    property->release();
    return true;
}

// Caller holds _pmTraceLock. Publish a copy, never an alias of mutable storage.
void Ath10kPCIDevice::pmTracePublish(IOService *destination, bool previous)
{
#if ATH10K_DIAGNOSTICS
    Ath10k::PMTraceRecord ordered[Ath10k::PMTrace::capacity];
    const UInt32 count = _pmTrace.copyOrdered(ordered);
    const char *history = previous ? "Ath10kPMPreviousEventHistory" : "Ath10kPMEventHistory";
    bool published = false;
    if (count) {
        OSData *data = OSData::withBytes(ordered, count * sizeof(ordered[0]));
        if (data) {
            published = destination->setProperty(history, data);
            data->release();
        }
    }
    destination->setProperty(previous ? "Ath10kPMPreviousHistoryPublished" : "Ath10kPMHistoryPublished", published);
    const UInt32 startupCount = _pmTrace.copyStartup(ordered);
    bool startupPublished = false;
    if (startupCount) {
        OSData *data = OSData::withBytes(ordered, startupCount * sizeof(ordered[0]));
        if (data) {
            startupPublished = destination->setProperty(previous ? "Ath10kPMPreviousStartupHistory" : "Ath10kPMStartupHistory", data);
            data->release();
        }
    }
    destination->setProperty(previous ? "Ath10kPMPreviousStartupHistoryPublished" : "Ath10kPMStartupHistoryPublished", startupPublished);
    destination->setProperty(previous ? "Ath10kPMPreviousStartupCount" : "Ath10kPMStartupCount", startupCount, 32);
    destination->setProperty(previous ? "Ath10kPMPreviousGeneralSuppressed" : "Ath10kPMGeneralSuppressed", _pmTrace.generalSuppressed, 32);
    if (!previous) {
        destination->setProperty("Ath10kPMPriorityCanSleep", _pmTrace.priorityCanSleep, 32);
        destination->setProperty("Ath10kPMPriorityWillSleep", _pmTrace.priorityWillSleep, 32);
        destination->setProperty("Ath10kPMPriorityWillPowerOn", _pmTrace.priorityWillPowerOn, 32);
        destination->setProperty("Ath10kPMPriorityPoweredOn", _pmTrace.priorityPoweredOn, 32);
        destination->setProperty("Ath10kPMPriorityWillNotSleep", _pmTrace.priorityWillNotSleep, 32);
        destination->setProperty("Ath10kPMPriorityCapabilityChange", _pmTrace.priorityCapability, 32);
        destination->setProperty("Ath10kPMPriorityOtherMessages", _pmTrace.priorityOther, 32);
        destination->setProperty("Ath10kPMGeneralCanSleep", _pmTrace.generalCanSleep, 32);
        destination->setProperty("Ath10kPMGeneralWillSleep", _pmTrace.generalWillSleep, 32);
        destination->setProperty("Ath10kPMGeneralWillPowerOn", _pmTrace.generalWillPowerOn, 32);
        destination->setProperty("Ath10kPMGeneralPoweredOn", _pmTrace.generalPoweredOn, 32);
        destination->setProperty("Ath10kPMGeneralWillNotSleep", _pmTrace.generalWillNotSleep, 32);
        destination->setProperty("Ath10kPMGeneralCapabilityChange", _pmTrace.generalCapability, 32);
        destination->setProperty("Ath10kPMGeneralOtherMessages", _pmTrace.generalOther, 32);
        destination->setProperty("Ath10kPMPowerDispatchCalls", _pmTrace.powerDispatchCalls, 32);
        destination->setProperty("Ath10kPMPowerDispatchSuccess", _pmTrace.powerDispatchSuccess, 32);
        destination->setProperty("Ath10kPMPowerDispatchFailures", _pmTrace.powerDispatchFailures, 32);
    }
    if (previous) {
        destination->setProperty("Ath10kPMPreviousDriverGeneration", getRegistryEntryID(), 64);
        destination->setProperty("Ath10kPMPreviousEventCount", _pmTrace.sequence, 32);
        return;
    }
    destination->setProperty("Ath10kPMEventCount", _pmTrace.sequence, 32);
    destination->setProperty("Ath10kPMPolicyMakerCalls", _pmTrace.policyCalls, 32);
    destination->setProperty("Ath10kPMSetStateCalls", _pmTrace.setStateCalls, 32);
    destination->setProperty("Ath10kPMPriorityRootCalls", _pmTrace.priorityCalls, 32);
    destination->setProperty("Ath10kPMGeneralRootCalls", _pmTrace.generalCalls, 32);
    destination->setProperty("Ath10kPMProviderWillChangeCount", _pmTrace.providerWill, 32);
    destination->setProperty("Ath10kPMProviderDidChangeCount", _pmTrace.providerDid, 32);
#endif // ATH10K_DIAGNOSTICS
}
void Ath10kPCIDevice::pmTraceEvent(Ath10k::PMTraceEvent event, UInt32 a, UInt32 b, UInt32 c)
{
#if ATH10K_DIAGNOSTICS
    if (!_pmTraceLock)
        return;
    IOLockLock(_pmTraceLock);
    uint64_t tick = 0, ns = 0;
    clock_get_uptime(&tick);
    absolutetime_to_nanoseconds(tick, &ns);
    const bool retained = _pmTrace.add(ns / 1000000u, event, a, b, c);
    const UInt32 sequence = _pmTrace.sequence;
    if (retained)
        pmTracePublish(this, false);
    else {
        setProperty("Ath10kPMEventCount", sequence, 32);
        setProperty("Ath10kPMGeneralRootCalls", _pmTrace.generalCalls, 32);
        setProperty("Ath10kPMGeneralSuppressed", _pmTrace.generalSuppressed, 32);
        setProperty("Ath10kPMClamshellCalls", _pmTrace.clamshellCalls, 32);
        setProperty("Ath10kPMAssertionCalls", _pmTrace.assertionCalls, 32);
        setProperty("Ath10kPMGeneralWillSleep", _pmTrace.generalWillSleep, 32);
        setProperty("Ath10kPMGeneralPoweredOn", _pmTrace.generalPoweredOn, 32);
        setProperty("Ath10kPMGeneralWillNotSleep", _pmTrace.generalWillNotSleep, 32);
        setProperty("Ath10kPMGeneralCapabilityChange", _pmTrace.generalCapability, 32);
        setProperty("Ath10kPMGeneralOtherMessages", _pmTrace.generalOther, 32);
    }
    IOLockUnlock(_pmTraceLock);
    if (!retained)
        return;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: PMTRACE id=%llx seq=%u event=%u a=0x%x b=0x%x c=0x%x uptime-ms=%llu\n",
                      static_cast<unsigned long long>(getRegistryEntryID()), sequence, static_cast<UInt32>(event), a, b, c,
                      static_cast<unsigned long long>(ns / 1000000u));
#endif // ATH10K_DIAGNOSTICS
}
void Ath10kPCIDevice::pmTraceSnapshot(Ath10k::PMTraceEvent event, IOService *provider)
{
#if ATH10K_DIAGNOSTICS
    if (!_pmTraceLock)
        return;
    const bool selfPresent = pmPropertyPresent(this), providerPresent = pmPropertyPresent(provider);
    // getPowerState() reports the completed ordinal, not a PCI D-state.
    // Without the property, report unknown instead of conflating it with OFF.
    const UInt32 selfState = selfPresent ? getPowerState() : 0xffffffffu;
    const UInt32 providerState = providerPresent ? provider->getPowerState() : 0xffffffffu;
    setProperty("Ath10kPMPropertyPresent", selfPresent);
    setProperty("Ath10kPMProviderPropertyPresent", providerPresent);
    setProperty("Ath10kPMCurrentState", selfState, 32);
    setProperty("Ath10kPMProviderState", providerState, 32);
    setProperty("Ath10kPMSnapshotEvent", static_cast<UInt32>(event), 32);
    pmTraceEvent(event, (selfPresent ? 1u : 0u) | (providerPresent ? 2u : 0u), selfState, providerState);
#endif // ATH10K_DIAGNOSTICS
}
void Ath10kPCIDevice::pmTraceRuntimeSample(UInt64 tickMs)
{
#if ATH10K_DIAGNOSTICS
    // Called only under the existing runtime gate; no new timer or work loop.
    if (!_pmTraceLock || _pmRuntimeSampleDone)
        return;
    if (!_pmRuntimeSampleAt) {
        _pmRuntimeSampleAt = tickMs + 1000;
        return;
    }
    if (tickMs < _pmRuntimeSampleAt)
        return;
    _pmRuntimeSampleDone = true;
    pmTraceSnapshot(Ath10k::PMTraceEvent::RuntimeSample, _pci);
#endif // ATH10K_DIAGNOSTICS
}
IOReturn Ath10kPCIDevice::registerWithPolicyMaker(IOService *policyMaker)
{
    pmTraceEvent(Ath10k::PMTraceEvent::PolicyMakerEnter, policyMaker == this, policyMaker != nullptr);
    IOReturn result = kIOReturnNotReady;
    // The observed policy maker is this controller. Do not register on an
    // unexpected object or try to resurrect a stopped PM lifecycle.
    if (policyMaker != this)
        result = kIOReturnBadArgument;
    else if (_pmRegistrationSubmitted)
        result = pmPropertyPresent(this) ? kIOReturnSuccess : kIOReturnNotReady;
    else if (_wmiWorkLoop && _wmiLive.prepared && !powerIOBlocked() && pmPropertyPresent(this)) {
        static IOPMPowerState states[2] = {
            { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
            { kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }
        };
        result = policyMaker->registerPowerDriver(this, states, 2);
        _pmRegistrationSubmitted = result == kIOReturnSuccess;
    }
    ATH10K_DIAG_PROP("Ath10kPowerDriverRegistrationResult", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
    ATH10K_DIAG_PROP("Ath10kPowerDriverRegistered", _pmRegistrationSubmitted);
    pmTraceEvent(Ath10k::PMTraceEvent::RegisterResult, static_cast<UInt32>(result));
    pmTraceSnapshot(Ath10k::PMTraceEvent::AfterRegisterRequest, _pci);
    pmTraceEvent(Ath10k::PMTraceEvent::PolicyMakerReturn, static_cast<UInt32>(result));
    return result;
}
IOReturn Ath10kPCIDevice::generalPowerObserver(void *target, void *, UInt32 message, IOService *, void *, vm_size_t size)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, static_cast<OSObject *>(target));
    if (!self)
        return kIOReturnBadArgument;
    self->pmTraceEvent(Ath10k::PMTraceEvent::GeneralRoot, message, static_cast<UInt32>(size));
    // Kernel notification returnValue starts at zero (XNU IOServicePM.cpp).
    // Do not mutate the message, send a second ACK, veto, or dispatch power work.
    return kIOReturnSuccess;
}
void Ath10kPCIDevice::preparePMObservers()
{
    if (!_pmTraceLock)
        return;
    if (getPMRootDomain())
        _pmGeneralNotifier = registerSleepWakeInterest(generalPowerObserver, this, nullptr);
    ATH10K_DIAG_PROP("Ath10kPMGeneralObserverRegistered", _pmGeneralNotifier != nullptr);
    pmTraceEvent(Ath10k::PMTraceEvent::GeneralRegistration, _pmGeneralNotifier != nullptr);
    ATH10K_DIAG_PROP("Ath10kPMProviderInterestRequested", false);
    if (!_pci || !pmPropertyPresent(_pci))
        return;
    auto *observer = new Ath10kPMProviderObserver;
    if (!observer)
        return;
    if (!observer->init()) {
        observer->release();
        return;
    }
    observer->owner = this;
    _pmProviderObserver = observer;
    const auto flags = _pci->registerInterestedDriver(observer);
    // Return value is capability flags, NOT registration success.
    ATH10K_DIAG_PROP("Ath10kPMProviderInterestRequested", true);
    ATH10K_DIAG_PROP("Ath10kPMProviderInterestFlags", static_cast<UInt32>(flags), 32);
    pmTraceEvent(Ath10k::PMTraceEvent::ProviderInterest, static_cast<UInt32>(flags));
}
void Ath10kPCIDevice::releasePMObservers()
{
    if (_pmGeneralNotifier) {
        _pmGeneralNotifier->remove();
        _pmGeneralNotifier = nullptr;
    }
    if (_pmProviderObserver) {
        // The provider remains open until after this synchronous deregistration.
        const IOReturn result = _pci->deRegisterInterestedDriver(_pmProviderObserver);
        pmTraceEvent(Ath10k::PMTraceEvent::ProviderDeregister, static_cast<UInt32>(result));
        _pmProviderObserver->release();
        _pmProviderObserver = nullptr;
    }
}

// A successful submission is not a completed PM transition. The final
// arming check is repeated under the hardware gate.
bool Ath10kPCIDevice::pmReadyForRuntime()
{
    return _pmRegistrationSubmitted && !powerIOBlocked() && pmPropertyPresent(this) && getPowerState() == 1;
}
bool Ath10kPCIDevice::pmCanQuiesce()
{
    // A registered controller must not issue ordinary teardown MMIO when
    // the completed state is unknown/OFF. DeviceOff callbacks themselves
    // run before the transition and use the dedicated power-event path.
    return !_pmRegistrationSubmitted || (pmPropertyPresent(this) && getPowerState() == 1);
}
void Ath10kPCIDevice::quarantineRuntimeWithoutMMIO(const char *reason)
{
    OSBitOrAtomic(3, &_powerIOBlock);
    _dmaQuarantine = true;
    stopRuntimeWorkerIRQ();
    if (_wmiTimer) {
        _wmiTimer->cancelTimeout();
        _wmiTimer->disable();
    }
    // Remove the bootstrap handler without restoring PCI config registers.
    if (_pci && _irqRegistered && _irqIndex >= 0) {
        if (_irqEnabled && _pci->disableInterrupt(_irqIndex) != kIOReturnSuccess) {
            ATH10K_LOG_ERROR("irq", "PM quarantine could not disable IRQ index=%d", _irqIndex);
        } else if (_pci->unregisterInterrupt(_irqIndex) == kIOReturnSuccess) {
            _irqRegistered = false;
            _irqEnabled = false;
            _irqPrepared = false;
        } else {
            // Keep registration identity intact so teardown can retry.
            ATH10K_LOG_ERROR("irq", "PM quarantine could not unregister IRQ index=%d", _irqIndex);
        }
    } else {
        _irqEnabled = false;
        _irqPrepared = false;
    }
    _wmiLive.active = false;
    _wmiLive.prepared = false;
    _wmiLive.status = reason;
    _power.needsRestart = true;
    _power.status = "pm-quarantined";
    ATH10K_DIAG_PROP("Ath10kDMAQuarantine", true);
    ATH10K_DIAG_PROP("Ath10kWMIRuntimeActive", false);
    ATH10K_DIAG_PROP("Ath10kWMIRuntimePrepared", false);
    ATH10K_DIAG_PROP("Ath10kPMQuiesceQuarantined", true);
    publishPowerState();
}
bool Ath10kPCIDevice::waitForInitialPower()
{
    // Deferred thread only; never sleep holding the network/hardware gate.
    bool ready = false;
    for (unsigned attempt = 0; attempt <= 250; ++attempt) {
        if (powerIOBlocked() || isInactive() || !pmPropertyPresent(this))
            break;
        if (pmReadyForRuntime()) {
            ready = true;
            break;
        }
        if (attempt < 250)
            IOSleep(20);
    }
    ATH10K_DIAG_PROP("Ath10kPMInitialOnConfirmed", ready);
    pmTraceSnapshot(Ath10k::PMTraceEvent::InitialOnSample, _pci);
    return ready;
}

IOReturn Ath10kPCIDevice::controlPMTeardown(OSObject *owner, void *, void *, void *, void *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self)
        return kIOReturnBadArgument;
    if (self->_pmStopping)
        return self->_pmTeardownSafe ? kIOReturnSuccess : kIOReturnError;
    self->_pmStopping = true;
    OSBitOrAtomic(3, &self->_powerIOBlock);
    if (!self->_pci)
        return kIOReturnNotReady;
    // If a sleep transition already quiesced the device, do not touch PCI
    // registers again while it may be off. Preserve quarantine on uncertainty.
    if (self->_systemSuspended || self->_power.needsRestart) {
        self->_pmTeardownSafe = self->_power.dmaIsolated && !self->_dmaQuarantine && !self->_wmiLive.prepared && !self->_wmiLive.active && !self->_runtimeActive && !self->_runtimeInterruptsEnabled && !self->_irqRegistered;
    } else if (!self->pmCanQuiesce()) {
        ATH10K_DIAG_PROP_AT(*self, "Ath10kPMQuiesceSkippedUnknownPower", true);
    } else {
        self->endWMIRuntime("stopped-before-pmstop");
        if (self->_runtimeActive || self->_runtimeInterruptsEnabled) {
            const bool irqOK = self->stopRuntimeCEIRQ();
            const bool resetOK = irqOK && self->quiesceTargetAfterBMI();
            if (resetOK)
                self->releaseTargetWake(self->_runtimeWakeAsserted);
            else
                self->_dmaQuarantine = true;
            self->_runtimeWakeAsserted = false;
        }
        self->restorePCIeBringupParity();
        self->_pmTeardownSafe = self->stopDMAForRelease(true) && !self->_dmaQuarantine;
    }
    if (!self->_pmTeardownSafe) {
        self->quarantineRuntimeWithoutMMIO("stop-dma-quarantined");
    }
    ATH10K_DIAG_PROP_AT(*self, "Ath10kPMTeardownSafe", self->_pmTeardownSafe);
    return self->_pmTeardownSafe ? kIOReturnSuccess : kIOReturnError;
}
bool Ath10kPCIDevice::preparePowerTeardown()
{
    if (!_pci)
        return false; // stop already released resources, or start failed before PCI setup.
    const IOReturn result = _wmiWorkLoop ? _wmiWorkLoop->runAction(controlPMTeardown, this) : (_pmRegistrationSubmitted ? kIOReturnNotReady : controlPMTeardown(this, nullptr, nullptr, nullptr, nullptr));
    if (result != kIOReturnSuccess)
        _dmaQuarantine = true;
    return result == kIOReturnSuccess;
}
