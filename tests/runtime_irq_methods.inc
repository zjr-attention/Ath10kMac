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

