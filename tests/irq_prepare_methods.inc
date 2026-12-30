bool Ath10kPCIDevice::prepareIRQParity()
{
    // Never overwrite a live provider registration or an outstanding INTx
    // configuration rollback. A second prepare attempt must first complete
    // teardown; otherwise the original handler identity is lost.
    if (_irqRegistered || _intxConfigChanged) {
        _dmaQuarantine = true;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: refusing IRQ prepare with outstanding registration/configuration\n");
        return false;
    }
    if (!_irqCallbackContext) {
        _irqCallbackContext = new Ath10kIRQCallbackContext;
        if (!_irqCallbackContext || !_irqCallbackContext->initializeContext()) {
            if (_irqCallbackContext)
                _irqCallbackContext->release();
            _irqCallbackContext = nullptr;
            return false;
        }
    }
    _irqPrepareAttempted = true;
    _irqPrepared = _irqRegistered = _irqEnabled = false;
    _irqMessaged = false;
    _irqIndex = -1;
    _irqType = 0;
    _irqObservedCount = 0;
    _msiControlBefore = _msiControlAfterRegister = _msiControlPostReset = _msiControlAfterWait = 0xffffu;
    if (!_pci)
        return false;
    if (_hasMSI && _msiCapOffset)
        _msiControlBefore = _pci->configRead16(_msiCapOffset + kMSIMessageControlOffset);
    SInt32 legacy = -1, msi = -1;
    UInt32 legacyType = 0, msiType = 0;
    for (SInt32 index = 0; index < 32; ++index) {
        int type = 0;
        if (_pci->getInterruptType(index, &type) != kIOReturnSuccess)
            break;
        if (type & kIOInterruptTypePCIMessaged) {
            if (msi < 0) {
                msi = index;
                msiType = UInt32(type);
            }
        } else if (legacy < 0) {
            legacy = index;
            legacyType = UInt32(type);
        }
    }
    if (msi >= 0) {
        _irqIndex = msi;
        _irqType = msiType;
        _irqMessaged = true;
        if (_pci->registerInterrupt(msi, _irqCallbackContext, &Ath10kPCIDevice::interruptHandler, nullptr) == kIOReturnSuccess) {
            _irqRegistered = true;
            _irqCallbackContextEverRegistered = true;
            if (_hasMSI && _msiCapOffset)
                _msiControlAfterRegister = _pci->configRead16(_msiCapOffset + kMSIMessageControlOffset);
            if (!_hasMSI || !_msiCapOffset || (_msiControlAfterRegister & kMSIControlEnable)) {
                _irqPrepared = true;
                logMSIState("msi-ready");
                return true;
            }
            const IOReturn unregisterResult = _pci->unregisterInterrupt(msi);
            if (unregisterResult != kIOReturnSuccess) {
                _dmaQuarantine = true;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: MSI rollback unregister failed result=0x%x\n", unregisterResult);
                return false;
            }
            _irqRegistered = false;
        }
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: MSI unavailable; trying INTx index=%d\n", legacy);
    }
    if (legacy < 0) {
        _irqIndex = -1;
        return false;
    }
    _irqIndex = legacy;
    _irqType = legacyType;
    _irqMessaged = false;
    _intxCommandBefore = _pci->configRead16(kIOPCIConfigCommand);
    if (_intxCommandBefore == 0xffffu)
        return false;
    _intxMSIBefore = (_hasMSI && _msiCapOffset) ? _msiControlBefore : 0;
    if (_intxMSIBefore == 0xffffu)
        return false;
    _intxConfigChanged = true;
    if (_hasMSI && _msiCapOffset) {
        _pci->configWrite16(_msiCapOffset + kMSIMessageControlOffset, _intxMSIBefore & ~kMSIControlEnable);
        if (_pci->configRead16(_msiCapOffset + kMSIMessageControlOffset) & kMSIControlEnable) {
            teardownIRQParity();
            return false;
        }
    }
    // Keep the shared line quiet throughout polled bootstrap. IOFilter takes
    // ownership before clearing Interrupt Disable. Never alter bus mastering.
    _pci->configWrite16(kIOPCIConfigCommand, _intxCommandBefore | UInt16(0x400));
    if (_pci->configRead16(kIOPCIConfigCommand) != (_intxCommandBefore | 0x400)) {
        teardownIRQParity();
        return false;
    }
    if (_pci->registerInterrupt(legacy, _irqCallbackContext, &Ath10kPCIDevice::interruptHandler, nullptr) != kIOReturnSuccess) {
        teardownIRQParity();
        return false;
    }
    _irqRegistered = true;
    // Provider registration may restore PCI configuration; verify the fence
    // again before ROM initialization can raise any target cause.
    _pci->configWrite16(kIOPCIConfigCommand, _intxCommandBefore | UInt16(0x400));
    if (_pci->configRead16(kIOPCIConfigCommand) != (_intxCommandBefore | 0x400)) {
        teardownIRQParity();
        return false;
    }
    _irqPrepared = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: INTx prepared index=%d bootstrap=polling shared-filter=runtime\n", legacy);
    return true;
}

bool Ath10kPCIDevice::teardownIRQParity()
{
    if (!_pci)
        return !_irqRegistered;
    if (_irqRegistered && _irqIndex >= 0) {
        if (_irqEnabled) {
            const IOReturn disableResult = _pci->disableInterrupt(_irqIndex);
            if (disableResult != kIOReturnSuccess) {
                _dmaQuarantine = true;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: IRQ disable failed result=0x%x\n", disableResult);
                return false;
            }
        }
        const IOReturn unregisterResult = _pci->unregisterInterrupt(_irqIndex);
        if (unregisterResult != kIOReturnSuccess) {
            _dmaQuarantine = true;
            _irqEnabled = false;
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: IRQ unregister failed index=%d result=0x%x\n", _irqIndex, unregisterResult);
            return false;
        }
        _irqRegistered = false;
    }
    _irqEnabled = false;
    _irqPrepared = false;
    // Also restore after the raw handler was handed to IOFilterEventSource.
    if (_intxConfigChanged) {
        bool restored = true;
        const UInt16 command = _pci->configRead16(kIOPCIConfigCommand);
        if (command == 0xffffu)
            restored = false;
        else {
            const UInt16 desired = (command & ~UInt16(0x400)) | ((_dmaQuarantine ? UInt16(0x400) : _intxCommandBefore) & 0x400);
            _pci->configWrite16(kIOPCIConfigCommand, desired);
            const UInt16 after = _pci->configRead16(kIOPCIConfigCommand);
            restored = after != 0xffffu && (after & 0x400) == (desired & 0x400);
        }
        if (_hasMSI && _msiCapOffset) {
            const UInt16 current = _pci->configRead16(_msiCapOffset + kMSIMessageControlOffset);
            if (current == 0xffffu)
                restored = false;
            else {
                const UInt16 desired = (current & ~kMSIControlEnable) | (_dmaQuarantine ? 0 : (_intxMSIBefore & kMSIControlEnable));
                _pci->configWrite16(_msiCapOffset + kMSIMessageControlOffset, desired);
                const UInt16 after = _pci->configRead16(_msiCapOffset + kMSIMessageControlOffset);
                restored = restored && after != 0xffffu && (after & kMSIControlEnable) == (desired & kMSIControlEnable);
            }
        }
        if (restored)
            _intxConfigChanged = false;
        else
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: INTx config restoration unverified\n");
    }
    return !_irqRegistered && !_intxConfigChanged;
}

