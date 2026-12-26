bool Ath10kPCIDevice::preparePowerNotifications()
{
    if (_powerNotifier)
        return true;
    setProperty("Ath10kPowerRawNotificationCount", static_cast<UInt32>(0), 32);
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
        setProperty("Ath10kPowerLastEventFailure", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
        if (_pci) {
            _pci->setProperty("Ath10kRecoveryPowerFailureEvent", static_cast<UInt32>(event), 32);
            _pci->setProperty("Ath10kRecoveryPowerFailureResult", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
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
    const UInt32 count = static_cast<UInt32>(OSIncrementAtomic(&self->_powerRawNotifications)) + 1u;
    self->setProperty("Ath10kPowerRawNotificationCount", count, 32);
    // IOKit message IDs have the high bit set. Store as zero-extended 64-bit
    // so ioreg does not print the sign-extended 32-bit value.
    self->setProperty("Ath10kPowerLastNotification", static_cast<UInt64>(message), 64);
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
        self->setProperty("Ath10kPowerCapabilityFrom", note->fromCapabilities, 32);
        self->setProperty("Ath10kPowerCapabilityTo", note->toCapabilities, 32);
        self->setProperty("Ath10kPowerCapabilityFlags", note->changeFlags, 32);
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: POWER capability flags=0x%x from=0x%x to=0x%x\n", note->changeFlags, note->fromCapabilities, note->toCapabilities);
        if (note->changeFlags == kIOPMSystemCapabilityWillChange && hadCPU && !hasCPU) {
            const IOReturn result = self->requestPowerEvent(Ath10k::PowerEvent::CapabilitySleep);
            self->setProperty("Ath10kPowerLastCapabilityResult", static_cast<UInt32>(result), 32);
        } else if (note->changeFlags == kIOPMSystemCapabilityDidChange && !hadCPU && hasCPU) {
            const IOReturn result = self->requestPowerEvent(Ath10k::PowerEvent::CapabilityWake);
            self->setProperty("Ath10kPowerLastCapabilityResult", static_cast<UInt32>(result), 32);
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

