#include "Ath10kPCIDevice.hpp"
#include <libkern/OSAtomic.h>
#include <machine/machine_routines.h>
#include <sys/kpi_mbuf.h>

UInt64 Ath10k::uptimeNS()
{
    uint64_t t = 0, ns = 0;
    clock_get_uptime(&t);
    absolutetime_to_nanoseconds(t, &ns);
    return ns;
}

// Separate IOKit callback owner for the RX-reserve timer. The context is
// owned by Ath10kPCIDevice and remains alive until the timer event source has
// been removed/released after a successful WorkLoop drain. Its device pointer
// is non-owning; stop/free synchronously drains the callback before clearing it.
class Ath10kRXReserveTimerContext : public OSObject {
OSDeclareDefaultStructors(Ath10kRXReserveTimerContext)
public:
    // OSObject::init() is protected; expose initialization through the
    // subclass so allocation sites do not violate the IOKit access contract.
    bool initializeContext() { return OSObject::init(); }
    Ath10kPCIDevice *device = nullptr;
};
OSDefineMetaClassAndStructors(Ath10kRXReserveTimerContext, OSObject)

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
    // behind the wake lock or wake a sleeping target. All interrupt contexts
    // now use the same no-wake/deferred contract.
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
    const bool permitted = !self->powerIOBlocked() || self->_runtimePowerCleanup;
    if (!permitted) {
        IOSimpleLockUnlockEnableInterrupt(self->_runtimeWakeLock, state);
        return Ath10kRegisterIO::AccessResult::Denied;
    }
    // Never perform SOC_WAKE/RTC polling from an MMIO access hook. The old
    // implementation could hold this interrupt-disabling lock for 30 ms.
    // Runtime target idle sleep is now hard-disabled; if an unexpected sleep
    // state is observed, release the lock and let the caller defer/retry.
    if (!self->_runtimePower.awake) {
        IOSimpleLockUnlockEnableInterrupt(self->_runtimeWakeLock, state);
        return Ath10kRegisterIO::AccessResult::Deferred;
    }
    // Keep the short lock across the actual MMIO so idle/cleanup cannot race
    // the register transaction. No wake polling or delay occurs under it.
    return Ath10kRegisterIO::AccessResult::Granted;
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
    // Target idle sleep is hard-disabled, so teardown must not need a wake
    // handshake. Never poll RTC/SOC_WAKE while holding the wake lock with
    // interrupts disabled. An unexpected asleep state fails closed and keeps
    // DMA mappings quarantined through the caller's existing teardown path.
    const bool awake = _runtimePower.awake;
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
    // Do not enter target idle-sleep while runtimeMMIOBegin() still performs
    // the wake handshake under IOSimpleLockLockDisableInterrupt(). This is a
    // deliberate stability fallback: radio-level 802.11 power save remains
    // independent, but PCIe target idle sleep/ASPM stays disabled by default.
    // Re-enable only after a lock-free wake state machine and race tests land.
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
#if ATH10K_DIAGNOSTICS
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
#endif // ATH10K_DIAGNOSTICS
}

// MSI/INTx top half: mask the QCA PCIe notification, then schedule the shared
// work loop. No DMA sync, mbuf allocation, parsing or queue service here.
// Linux v6.12 pci.c: ath10k_pci_interrupt_handler / ath10k_pci_napi_poll.
// The filter can run on another CPU while the gated worker re-enables MSI.
// Serialize target register transactions, including the posted-write readback.
// Disable local interrupts while holding this short spin lock; otherwise a
// same-CPU filter could deadlock against the interrupted worker. No event-source
// enable/disable, allocation, DMA sync or work-loop action runs under this lock.
bool Ath10kPCIDevice::runtimeIRQMaskFailure()
{
    if (!_runtimeIRQLock)
        return true;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeIRQLock);
    const bool failed = _runtimeIRQMaskFailed;
    IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state);
    return failed;
}
bool Ath10kPCIDevice::maskRuntimeWorkerIRQ()
{
    if (!_runtimeIRQLock)
        return false;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeIRQLock);
    const bool ok = powerIOBlocked() || (!_runtimeIRQMaskFailed && maskRuntimeWorkerIRQLocked());
    IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state);
    return ok;
}
bool Ath10kPCIDevice::unmaskRuntimeWorkerIRQ()
{
    if (!_runtimeIRQLock)
        return false;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeIRQLock);
    const bool ok = powerIOBlocked() || (_runtimeIRQArmed && !_runtimeIRQMaskFailed && unmaskRuntimeWorkerIRQLocked());
    if (ok)
        _runtimeIRQWakePending = false;
    IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state);
    return ok;
}
Ath10kRegisterIO::AccessResult Ath10kPCIDevice::maskRuntimeWorkerIRQLockedResult()
{
    const auto &l = Ath10k::kQca6174RegisterLayout;
    UInt32 core = 0, flush = 0;
    auto result = _regs.write32Result(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress), 0);
    if (result != Ath10kRegisterIO::AccessResult::Granted) return result;
    result = _regs.write32Result(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrClearAddress), Ath10k::kPCIeIntrFirmwareMask | Ath10k::kPCIeIntrCEMaskAll);
    if (result != Ath10kRegisterIO::AccessResult::Granted) return result;
    result = _regs.read32Result(Ath10k::socCoreOffset(l, Ath10k::kCoreCtrlAddress), core);
    if (result != Ath10kRegisterIO::AccessResult::Granted) return result;
    result = _regs.write32Result(Ath10k::socCoreOffset(l, Ath10k::kCoreCtrlAddress), core & ~Ath10k::kCoreCtrlPCIeReg31Mask);
    if (result != Ath10kRegisterIO::AccessResult::Granted) return result;
    result = _regs.read32Result(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress), flush);
    if (result != Ath10kRegisterIO::AccessResult::Granted) return result;
    return flush == 0 ? Ath10kRegisterIO::AccessResult::Granted : Ath10kRegisterIO::AccessResult::Fault;
}
bool Ath10kPCIDevice::maskRuntimeWorkerIRQLocked()
{
    return maskRuntimeWorkerIRQLockedResult() == Ath10kRegisterIO::AccessResult::Granted;
}
bool Ath10kPCIDevice::unmaskRuntimeWorkerIRQLocked()
{
    const auto &l = Ath10k::kQca6174RegisterLayout;
    UInt32 core = 0, flush = 0;
    const UInt32 mask = Ath10k::kPCIeIntrFirmwareMask | Ath10k::kPCIeIntrCEMaskAll;
    _runtimeIRQUnmaskStep = 1;
    if (!_regs.write32(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress), mask))
        return false;
    _runtimeIRQUnmaskStep = 2;
    if (!_regs.read32(Ath10k::socCoreOffset(l, Ath10k::kCoreCtrlAddress), core))
        return false;
    _runtimeIRQUnmaskStep = 3;
    if (!_regs.write32(Ath10k::socCoreOffset(l, Ath10k::kCoreCtrlAddress), core | Ath10k::kCoreCtrlPCIeReg31Mask))
        return false;
    _runtimeIRQUnmaskStep = 4;
    if (!_regs.read32(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress), flush))
        return false;
    _runtimeIRQUnmaskEnableValue = flush;
    _runtimeIRQUnmaskStep = 5;
    if (flush != mask)
        return false;
    _runtimeIRQUnmaskStep = 0;
    return true;
}
bool Ath10kPCIDevice::runtimeIRQFilter(OSObject *owner, IOFilterInterruptEventSource *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self || !self->_runtimeIRQLock)
        return false;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(self->_runtimeIRQLock);
    if (!self->_runtimeIRQArmed || self->powerIOBlocked()) {
        IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
        return false;
    }
    // Coalesce repeated MSI notifications while a deferred wake/mask action
    // is already pending. The work-loop clears this only after mask readback.
    if (self->_irqMessaged && self->_runtimeIRQWakePending) {
        IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
        return true;
    }
    if (!self->_irqMessaged) {
        UInt32 cause = 0;
        const auto causeResult = self->_regs.read32Result(
            Ath10k::socCoreOffset(Ath10k::kQca6174RegisterLayout, Ath10k::kPCIeIntrCauseAddress), cause);
        if (causeResult != Ath10kRegisterIO::AccessResult::Granted) {
            OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxCauseReadFailureCount));
            switch (causeResult) {
            case Ath10kRegisterIO::AccessResult::Deferred:
                OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxCauseDeferredCount));
                break;
            case Ath10kRegisterIO::AccessResult::Denied:
                OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxCauseDeniedCount));
                break;
            case Ath10kRegisterIO::AccessResult::Fault:
            default:
                OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxCauseFaultCount));
                break;
            }
            // Preserve the established fail-closed INTx policy. These typed
            // counters explain why ownership could not be established; they do
            // not authorize claiming or replaying a shared-line interrupt.
            self->_runtimeIRQMaskFailed = true;
            IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
            return true;
        }
        if (cause == 0xffffffffu) {
            OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxCauseAllOnesCount));
            self->_runtimeIRQMaskFailed = true;
            IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
            return true;
        }
        if (!(cause & (Ath10k::kPCIeIntrFirmwareMask | Ath10k::kPCIeIntrCEMaskAll))) {
            OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxNotOursCount));
            IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
            return false;
        }
        OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxOwnedCount));
    }
    OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_irqObservedCount));
    const auto maskResult = self->maskRuntimeWorkerIRQLockedResult();
    if (maskResult == Ath10kRegisterIO::AccessResult::Deferred && self->_irqMessaged) {
        // MSI identifies this vector as ours. The work-loop action must acquire
        // wake access and verify the complete device-side mask before CE ACK.
        self->_runtimeIRQWakePending = true;
        IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
        return true;
    }
    if (maskResult != Ath10kRegisterIO::AccessResult::Granted) {
        if (!self->_irqMessaged)
            OSIncrementAtomic(reinterpret_cast<volatile SInt32 *>(&self->_runtimeIRQIntxMaskFailureCount));
        self->_runtimeIRQMaskFailed = true;
    }
    IOSimpleLockUnlockEnableInterrupt(self->_runtimeIRQLock, state);
    return true;
}
const char *Ath10kPCIDevice::startRuntimeWorkerIRQ()
{
    if (powerIOBlocked())
        return "runtime-power-blocked";
    if (!ATH10K_RUNTIME_IRQ)
        return nullptr;
    if (!_pci || !_irqPrepared || _irqIndex < 0 || !_wmiWorkLoop)
        return "runtime-irq-prerequisite";
    // An allocated source is not necessarily registered: addEventSource() can
    // fail after allocation. Only the fully attached source is reusable as-is.
    if (_runtimeIRQ && _runtimeIRQAdded)
        return nullptr;
    if (!_runtimeIRQLock)
        _runtimeIRQLock = IOSimpleLockAlloc();
    if (!_runtimeIRQLock)
        return "runtime-irq-lock-allocation";
    // Bootstrap registered a raw handler; hand it over only while both the
    // provider and the QCA target are masked. Its registration remains valid
    // until the replacement source has been constructed.
    if (!maskRuntimeWorkerIRQ())
        return "runtime-irq-mask";
    if (!_runtimeIRQ) {
        if (_irqRegistered) {
            if (_pci->unregisterInterrupt(_irqIndex) != kIOReturnSuccess)
                return "runtime-irq-handoff";
            _irqRegistered = false;
        }
        _runtimeIRQ = IOFilterInterruptEventSource::filterInterruptEventSource(
            this, runtimeIRQAction, runtimeIRQFilter, _pci, _irqIndex);
        if (!_runtimeIRQ)
            return "runtime-irq-allocation";
        // Capture only public IOKit metadata. Failure to query it is diagnostic,
        // not a reason to change interrupt ownership or abort runtime startup.
        _runtimeIRQAutoDisable = _runtimeIRQ->getAutoDisable();
        int providerInterruptType = -1;
        if (_pci->getInterruptType(_irqIndex, &providerInterruptType) == kIOReturnSuccess)
            _runtimeIRQProviderType = providerInterruptType;
        else
            _runtimeIRQProviderType = -1;
        _runtimeIRQMetadataValid = (_runtimeIRQProviderType >= 0);
    }
    _runtimeIRQ->disable();
    if (!_runtimeIRQAdded) {
        if (_wmiWorkLoop->addEventSource(_runtimeIRQ) != kIOReturnSuccess)
            return "runtime-irq-add";
        _runtimeIRQAdded = true;
    }
    for (UInt32 ce = 1; ce <= 3; ++ce) {
        const UInt32 base = Ath10k::ceBaseAddress(ce);
        UInt32 value = 0;
        // qcax host_is at +0x30 is write-one-to-clear, before servicing.
        if (!_regs.write32(base + Ath10k::kCEHostIS, Ath10k::kCEHostInterruptMask) || !_regs.write32(base + Ath10k::kCEHostIE, Ath10k::kCEHostCopyCompleteMask) || !_regs.read32(base + Ath10k::kCEHostIE, value) || value != Ath10k::kCEHostCopyCompleteMask)
            return "runtime-irq-ce-enable";
    }
    // CE4 deliberately stays polling-only, matching Linux's host config.
    // Firmware TX completions arrive on CE1 and wake the same worker.
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeIRQLock);
    _runtimeIRQMaskFailed = false;
    _runtimeIRQArmed = true;
    IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state);
    _runtimeIRQ->enable();
    if (!_irqMessaged) {
        const UInt16 command = _pci->configRead16(kIOPCIConfigCommand);
        if (command == 0xffffu)
            return "runtime-intx-pci-command";
        _pci->configWrite16(kIOPCIConfigCommand, command & ~UInt16(0x400));
        if (_pci->configRead16(kIOPCIConfigCommand) & 0x400)
            return "runtime-intx-pci-enable";
    }
    if (!unmaskRuntimeWorkerIRQ())
        return "runtime-irq-unmask";
    _runtimeInterruptsEnabled = true;
    _runtimeStatus = _irqMessaged ? "wmi-msi-worker" : "wmi-intx-worker";
    publishWMIRuntimeProperties();
    return nullptr;
}
void Ath10kPCIDevice::stopRuntimeWorkerIRQ()
{
    if (_runtimeIRQLock) {
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeIRQLock);
        _runtimeIRQArmed = false;
        _runtimeIRQWakePending = false;
        IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state);
    } else {
        _runtimeIRQArmed = false;
        _runtimeIRQWakePending = false;
    }
    if (_runtimeIRQ)
        _runtimeIRQ->disable();
    _runtimeIRQDeferred = false;
    // The caller's existing stopRuntimeCEIRQ() masks target causes, verifies
    // bus master/reset state and retains mappings on ambiguous failure.
}
void Ath10kPCIDevice::runtimeIRQAction(OSObject *owner, IOInterruptEventSource *source, int)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self || source != self->_runtimeIRQ || !self->_wmiLive.active || !self->_runtimeIRQArmed || self->powerIOBlocked())
        return;
    ++self->_runtimeIRQWorkers;
    // A deferred MSI filter may have been unable to acquire the wake lock or
    // the target may have been runtime-asleep. In the work-loop context, wake
    // and verify the full device-side mask before acknowledging any CE cause.
    if (!self->maskRuntimeWorkerIRQ() || self->runtimeIRQMaskFailure()) {
        self->endWMIRuntime("runtime-irq-mask");
        return;
    }
    for (UInt32 ce = 1; ce <= 3; ++ce)
        if (!self->_regs.write32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEHostIS, Ath10k::kCEHostInterruptMask)) {
            self->endWMIRuntime("runtime-irq-ack");
            return;
        }
    const char *error = self->serviceRuntime();
    if (error) {
        if (Ath10k::deferRetryableRuntimeState(self->_wmiLive, error, Ath10k::uptimeNS() / 1000000u)) {
            self->_runtimeIRQDeferred = true;
            if (self->_wmiTimer->setTimeoutMS(1) != kIOReturnSuccess)
                self->endWMIRuntime("runtime-timer-failed");
            return;
        }
        self->endWMIRuntime(error);
        return;
    }
    Ath10k::clearRetryableRuntimeState(self->_wmiLive);
    const bool mmioDeferred = self->_wmiLive.mmioDeferred;
    self->_wmiLive.mmioDeferred = false;
    UInt32 summary = 0;
    const auto summaryResult = self->_regs.read32Result(
        Ath10k::kQca6174RegisterLayout.ceWrapperBaseAddress, summary);
    if (summaryResult == Ath10kRegisterIO::AccessResult::Deferred) {
        // A concurrent MSI filter may briefly own the wake/MMIO lock, or the
        // target may still be transitioning to awake. This is not a hardware
        // fault: keep the interrupt masked and retry from the shared workloop.
        self->_runtimeIRQDeferred = true;
        if (self->_wmiTimer->setTimeoutMS(1) != kIOReturnSuccess)
            self->endWMIRuntime("runtime-timer-failed");
        return;
    }
    if (summaryResult != Ath10kRegisterIO::AccessResult::Granted) {
        self->endWMIRuntime(summaryResult == Ath10kRegisterIO::AccessResult::Denied
                                ? "runtime-irq-summary-denied"
                                : "runtime-irq-summary-fault");
        return;
    }
    // Recheck after processing to close the MSI lost-wakeup window. Defer
    // remaining work to the next bounded timer action (yield to output).
    // P1-04: a truncated service pass (time budget/quota) counts as remaining
    // work even when the CE cause snapshot is already clear.
    self->_runtimeIRQDeferred = mmioDeferred || self->_wmiLive.ce1RepostPending || self->_wmiLive.ce2RepostPending ||
                                self->_rxSetup.pendingMPDUs || self->_service.truncated || ((summary >> 8) & 0x0e);
    if (self->_runtimeIRQDeferred) {
        ++self->_runtimeIRQReschedules;
        if (self->_wmiTimer->setTimeoutMS(1) != kIOReturnSuccess) {
            self->endWMIRuntime("runtime-timer-failed");
            return;
        }
    } else {
        if (!self->unmaskRuntimeWorkerIRQ()) {
            self->endWMIRuntime("runtime-irq-unmask");
            return;
        }
        // Lost Wakeup 收尾：MSI 是边沿通知，masked 期间到达的一次事件不会
        // 被重放。unmask 之后必须重查一次 cause，把该事件转成一次 1 ms
        // 续调度（单次重读，不构成无界循环）。
        UInt32 recheck = 0;
        const auto recheckResult = self->_regs.read32Result(
            Ath10k::kQca6174RegisterLayout.ceWrapperBaseAddress, recheck);
        if (recheckResult == Ath10kRegisterIO::AccessResult::Deferred) {
            self->_runtimeIRQDeferred = true;
        } else if (recheckResult != Ath10kRegisterIO::AccessResult::Granted) {
            self->endWMIRuntime(recheckResult == Ath10kRegisterIO::AccessResult::Denied
                                    ? "runtime-irq-summary-denied"
                                    : "runtime-irq-summary-fault");
            return;
        } else if (((recheck >> 8) & 0x0e) != 0) {
            self->_runtimeIRQDeferred = true;
        }
        if (self->_runtimeIRQDeferred) {
            ++self->_runtimeIRQReschedules;
            if (self->_wmiTimer->setTimeoutMS(1) != kIOReturnSuccess) {
                self->endWMIRuntime("runtime-timer-failed");
                return;
            }
        }
    }
    bool asleep = false;
    error = self->idleRuntimePower(self->_runtimeIRQDeferred, asleep);
    if (error)
        self->endWMIRuntime(error);
}

// Reserve worker uses a different work loop. The short lock protects only
// mbuf ownership and counts; allocate/free/copy/input never hold it.
bool Ath10kPCIDevice::prepareRXReserve()
{
    if (!ATH10K_RX_RESERVE)
        return true;

    // Preparation is called before the data path is enabled. If a previous
    // attempt left a partial resource set (or a caller retries preparation),
    // drain it before replacing any pointer. releaseRXReserve() is idempotent.
    if (_rxReserveRuntime.hasResources() || _rxReserveRuntime.count()) {
        if (!releaseRXReserve()) {
            _dmaQuarantine = true;
            return false;
        }
    }
    if (!_rxReserveRuntime.beginPrepare())
        return false;

    _rxReserveTimerContext = new Ath10kRXReserveTimerContext;
    if (!_rxReserveTimerContext || !_rxReserveTimerContext->initializeContext()) {
        if (_rxReserveTimerContext)
            _rxReserveTimerContext->release();
        _rxReserveTimerContext = nullptr;
        _rxReserveRuntime.beginRelease();
        if (!_rxReserveRuntime.drain(this) || !_rxReserveRuntime.releaseHandles())
            _dmaQuarantine = true;
        return false;
    }
    _rxReserveTimerContext->device = this;

    auto rollback = [this]() {
        if (!releaseRXReserve())
            _dmaQuarantine = true;
        return false;
    };

    if (!_rxReserveRuntime.prepare(_rxReserveTimerContext, rxReserveTimerFired))
        return rollback();

    // Before starting data service, prime a bounded reserve. Individual mbuf
    // allocation failures remain recoverable and retain direct-allocation
    // fallback; only failure to arm the refill timer aborts preparation.
    for (UInt32 i = 0; i < Ath10k::kRXReserveCapacity / Ath10k::kRXReserveRefillBudget; ++i)
        refillRXReserve();
    if (!_rxReserveRuntime.arm(10))
        return rollback();
    if (!_rxReserveRuntime.activate())
        return rollback();
    return true;
}
mbuf_t Ath10kPCIDevice::allocateRXReservePacket(UInt32 size)
{
    return allocatePacket(size);
}
bool Ath10kPCIDevice::validateRXReservePacket(mbuf_t packet, UInt32 size)
{
    return packet && !mbuf_next(packet) && mbuf_len(packet) >= size;
}
void Ath10kPCIDevice::freeRXReservePacket(mbuf_t packet)
{
    freePacket(packet);
}
void Ath10kPCIDevice::finalizeRXReservePacket(mbuf_t packet, UInt32 size)
{
    // Reserve entries are single mbufs, so both lengths can shrink without
    // leaving trailing data in an mbuf chain.
    mbuf_setlen(packet, size);
    mbuf_pkthdr_setlen(packet, size);
}
void Ath10kPCIDevice::refillRXReserve()
{
    _rxReserveRuntime.refill(
        Ath10k::kRXReserveRefillBudget, Ath10k::kEthernetFrameMax, *this,
        _perf.reserveFailures, _perf.reserveRefills);
}
void Ath10kPCIDevice::rxReserveTimerFired(OSObject *owner, IOTimerEventSource *timer)
{
    auto *context = OSDynamicCast(Ath10kRXReserveTimerContext, owner);
    auto *self = context ? context->device : nullptr;
    if (!self)
        return;
    // The OSObject proxy is independently owned from the embedded C++ Runtime.
    // Scheduling policy and low-water/rearm handling remain in the Runtime.
    self->_rxReserveRuntime.timerFired(
        timer, Ath10k::kRXReserveLowWater,
        [self]() { self->refillRXReserve(); }, self->_perf.reserveFailures);
}
mbuf_t Ath10kPCIDevice::takeRXPacket(UInt32 length)
{
    return _rxReserveRuntime.take(
        length, Ath10k::kEthernetFrameMax, *this,
        _perf.reserveHits, _perf.reserveMisses);
}
bool Ath10kPCIDevice::pauseRXReserve()
{
    // A failed WorkLoop barrier must prevent timer/lock destruction. The caller
    // may retry teardown; the Runtime keeps its handles intact until drained.
    return _rxReserveRuntime.drain(this);
}
bool Ath10kPCIDevice::releaseRXReserve()
{
    // Caller contract: the WMI/runtime WorkLoop has already been stopped and
    // drained before this method is entered. RX consumers call takeRXPacket()
    // only from that serialized runtime path. First drain the independent
    // reserve WorkLoop; only then may timer, mbufs, and lock be destroyed.
    if (!_rxReserveRuntime.releasing() && !_rxReserveRuntime.beginRelease())
        return !_rxReserveRuntime.hasResources() && !_rxReserveRuntime.count();
    if (!pauseRXReserve())
        return false;
    // Runtime is already stopped and the reserve worker has been drained.
    _rxReserveRuntime.releasePackets(*this);
    if (!_rxReserveRuntime.releaseHandles())
        return false;
    if (_rxReserveTimerContext) {
        _rxReserveTimerContext->device = nullptr;
        _rxReserveTimerContext->release();
        _rxReserveTimerContext = nullptr;
    }
    return true;
}
