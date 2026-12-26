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
    setProperty("Ath10kPowerDriverRegistrationResult", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
    setProperty("Ath10kPowerDriverRegistered", _pmRegistrationSubmitted);
    pmTraceEvent(Ath10k::PMTraceEvent::RegisterResult, static_cast<UInt32>(result));
    pmTraceSnapshot(Ath10k::PMTraceEvent::AfterRegisterRequest, _pci);
    pmTraceEvent(Ath10k::PMTraceEvent::PolicyMakerReturn, static_cast<UInt32>(result));
    return result;
}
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
        if (_irqEnabled)
            _pci->disableInterrupt(_irqIndex);
        _pci->unregisterInterrupt(_irqIndex);
        _irqRegistered = false;
    }
    _irqEnabled = false;
    _irqPrepared = false;
    _wmiLive.active = false;
    _wmiLive.prepared = false;
    _wmiLive.status = reason;
    _power.needsRestart = true;
    _power.status = "pm-quarantined";
    setProperty("Ath10kDMAQuarantine", true);
    setProperty("Ath10kWMIRuntimeActive", false);
    setProperty("Ath10kWMIRuntimePrepared", false);
    setProperty("Ath10kPMQuiesceQuarantined", true);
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
    setProperty("Ath10kPMInitialOnConfirmed", ready);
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
        self->setProperty("Ath10kPMQuiesceSkippedUnknownPower", true);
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
    self->setProperty("Ath10kPMTeardownSafe", self->_pmTeardownSafe);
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
