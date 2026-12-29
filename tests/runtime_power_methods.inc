bool Ath10kPCIDevice::prepareRuntimePower()
{
    // Hook before the MSI provider is enabled; polling fallback holds wake.
    if (!_runtimeWakeLock)
        _runtimeWakeLock = IOSimpleLockAlloc();
    if (!_runtimeWakeLock)
        return false;
    _runtimePower.awake = true;
    _runtimePower.asserted = _runtimeWakeAsserted;
    _runtimePowerCleanup = false;
    _regs.setAccessHook(runtimeMMIOBegin, runtimeMMIOEnd, this);
    return true;
}
Ath10kRegisterIO::AccessResult Ath10kPCIDevice::runtimeMMIOBegin(void *context, UInt32 offset, UInt64 &token)
{
    auto *self = static_cast<Ath10kPCIDevice *>(context);
    const auto &l = Ath10k::kQca6174RegisterLayout;
    if (offset == Ath10k::socWakeOffset(l) || offset == Ath10k::rtcStateOffset(l))
        return Ath10kRegisterIO::AccessResult::Granted;
    if (!self || !self->_runtimeWakeLock)
        return Ath10kRegisterIO::AccessResult::Fault;
    // The context check is per-CPU: a worker on another CPU must not inherit
    // an interrupt filter's no-wait policy. MSI filters defer rather than spin
    // behind the wake lock or wake a sleeping target; INTx keeps the bounded
    // wake path below until shared-line ownership semantics are validated.
    const bool interruptContext = ml_at_interrupt_context();
    if (interruptContext && self->_irqMessaged) {
        const IOInterruptState state = ml_set_interrupts_enabled(false);
        if (!IOSimpleLockTryLock(self->_runtimeWakeLock)) {
            ml_set_interrupts_enabled(state);
            return Ath10kRegisterIO::AccessResult::Deferred;
        }
        token = static_cast<UInt64>(state);
        const bool permitted = !self->powerIOBlocked() || self->_runtimePowerCleanup;
        if (!permitted) {
            IOSimpleLockUnlockEnableInterrupt(self->_runtimeWakeLock, state);
            return Ath10kRegisterIO::AccessResult::Denied;
        }
        if (!self->_runtimePower.awake) {
            IOSimpleLockUnlockEnableInterrupt(self->_runtimeWakeLock, state);
            return Ath10kRegisterIO::AccessResult::Deferred;
        }
        return Ath10kRegisterIO::AccessResult::Granted;
    }
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(self->_runtimeWakeLock);
    token = static_cast<UInt64>(state);
    // Non-MSI callers retain the bounded wake path. The MSI filter above is
    // strictly no-wait and never attempts SOC_WAKE/RTC polling in interrupt context.
    const UInt32 wakeBudget = interruptContext ? Ath10k::kInterruptWakeTimeoutUs : Ath10k::kRuntimeWakeTimeoutUs;
    const bool permitted = !self->powerIOBlocked() || self->_runtimePowerCleanup;
    const bool ok = permitted && self->_runtimePower.wake([self](UInt32 o, UInt32 &v) { return self->_regs.read32Direct(o, v); }, [self](UInt32 o, UInt32 v) { return self->_regs.write32Direct(o, v); }, [](UInt32 us) { IODelay(us); }, wakeBudget);
    self->_runtimeWakeAsserted = self->_runtimePower.asserted;
    if (!ok)
        IOSimpleLockUnlockEnableInterrupt(self->_runtimeWakeLock, state);
    // Retain the lock across the actual MMIO. A check followed by unlocking
    // would race the work-loop's sleep against an ISR's register access.
    if (!permitted)
        return Ath10kRegisterIO::AccessResult::Denied;
    return ok ? Ath10kRegisterIO::AccessResult::Granted : Ath10kRegisterIO::AccessResult::Fault;
}
void Ath10kPCIDevice::runtimeMMIOEnd(void *context, UInt32 offset, UInt64 token)
{
    const auto &l = Ath10k::kQca6174RegisterLayout;
    if (offset == Ath10k::socWakeOffset(l) || offset == Ath10k::rtcStateOffset(l))
        return;
    auto *self = static_cast<Ath10kPCIDevice *>(context);
    IOSimpleLockUnlockEnableInterrupt(self->_runtimeWakeLock, static_cast<IOInterruptState>(token));
}
bool Ath10kPCIDevice::runtimeASPM(bool enabled)
{
    if (!_pci || !_hasPCIe || !_pcieCapOffset || !_aspmDisableAttempted || _pcieLinkControlBefore == 0xffff)
        return !enabled;
    const UInt32 offset = _pcieCapOffset + 0x10;
    if (offset < 0x40 || offset + 2 > 0x100)
        return false;
    const UInt16 current = _pci->configRead16(offset);
    if (current == 0xffff)
        return false;
    // Only restore the platform's original L0s/L1 bits. Never enable modes
    // that firmware/BIOS disabled, and preserve all other Link Control bits.
    const UInt16 bits = enabled ? (_pcieLinkControlBefore & 3) : 0;
    _pci->configWrite16(offset, static_cast<UInt16>((current & ~3u) | bits));
    const UInt16 after = _pci->configRead16(offset);
    if (after == 0xffff || (after & 3) != bits)
        return false;
    _runtimeASPM = enabled && bits;
    return true;
}
bool Ath10kPCIDevice::finishRuntimePower()
{
    if (!_runtimeWakeLock)
        return true;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeWakeLock);
    _runtimePowerCleanup = true;
    _runtimePower.enabled = false;
    const bool awake = _runtimePower.wake([this](UInt32 o, UInt32 &v) { return _regs.read32Direct(o, v); },
                                          [this](UInt32 o, UInt32 v) { return _regs.write32Direct(o, v); }, [](UInt32 us) { IODelay(us); });
    _runtimeWakeAsserted = _runtimePower.asserted;
    IOSimpleLockUnlockEnableInterrupt(_runtimeWakeLock, state);
    const bool aspm = runtimeASPM(false);
    if (!awake || !aspm)
        ATH10K_LOG_ERROR("power", "runtime-finish-failed awake=%u aspm=%u asserted=%u failures=%u",
                         awake, aspm, _runtimePower.asserted, _runtimePower.failures);
    return awake && aspm;
}
const char *Ath10kPCIDevice::idleRuntimePower(bool pending, bool &asleep)
{
    asleep = false;
    if (!_runtimeWakeLock)
        return nullptr;
    const auto &s = _connection;
    const bool enabled = ATH10K_RUNTIME_TARGET_IDLE_SLEEP && _wmiLive.active && _runtimeIRQArmed &&
                         s.radio.requestedPS && s.radio.appliedPS && !powerIOBlocked();
    if (enabled != _runtimePower.enabled) {
        if (!runtimeASPM(enabled))
            return "runtime-aspm-readback";
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeWakeLock);
        _runtimePower.enabled = enabled;
        _runtimePower.activeMs = Ath10k::uptimeNS() / 1000000u;
        IOSimpleLockUnlockEnableInterrupt(_runtimeWakeLock, state);
    }
    const bool permitted = enabled && !pending && s.stage == Ath10k::LinkStage::Connected && s.portAuthorized && !s.cancelRequested && s.disconnect == Ath10k::DisconnectStage::None && !s.wmiOwned && !s.txOwned && !s.dataPending && !s.rekeyKind && !s.eapolPause && !s.txPauseMask && !s.radio.step && !s.radio.blocked && !s.radio.powerBlocked && !s.stats.step && !s.maintenance.step && !s.maintenance.blocked && !s.probe.active && s.csa.phase == Ath10k::ChannelSwitchPhase::Idle && _wmiScan.completed && !_wmiScan.txOwned && !_wmi.credits.outstanding && !_rxSetup.pendingMPDUs && !_rxSetup.rxDoneConsecutiveWaits && !_dmaQuarantine;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeWakeLock);
    const bool idle = _runtimePower.idle(Ath10k::uptimeNS() / 1000000u, permitted, s.rxPackets, s.txPackets, _wmiLive.rxCount);
    const bool ok = !idle || _runtimePower.sleep([this](UInt32 o, UInt32 &v) { return _regs.read32Direct(o, v); }, [this](UInt32 o, UInt32 v) { return _regs.write32Direct(o, v); });
    _runtimeWakeAsserted = _runtimePower.asserted;
    asleep = ok && !_runtimePower.awake;
    IOSimpleLockUnlockEnableInterrupt(_runtimeWakeLock, state);
    return ok ? nullptr : "runtime-target-sleep";
}
void Ath10kPCIDevice::publishRuntimePower()
{
    Ath10k::RuntimePowerState snapshot;
    if (_runtimeWakeLock) {
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeWakeLock);
        snapshot = _runtimePower;
        IOSimpleLockUnlockEnableInterrupt(_runtimeWakeLock, state);
    }
    setProperty("Ath10kPCIeIdleEnabled", snapshot.enabled);
    setProperty("Ath10kPCIeTargetAwake", snapshot.awake);
    setProperty("Ath10kPCIeTargetWakes", snapshot.wakes, 32);
    setProperty("Ath10kPCIeTargetSleeps", snapshot.sleeps, 32);
    setProperty("Ath10kPCIeWakeFailures", snapshot.failures, 32);
    setProperty("Ath10kPCIeRuntimeASPM", _runtimeASPM);
}

