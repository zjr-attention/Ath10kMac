bool Ath10kPCIDevice::verifyBootHIWord(UInt32 address, UInt32 value)
{
    if (!_boot.configAttempted || _boot.bmiClosed || _boot.rxOwned || !Ath10k::isBootHIWord(address))
        return false;
    _boot.lastHIAddress = address;
    _boot.lastHIExpected = value;
    _boot.lastHIObserved = 0xffffffffu;
    if (!bmiReadMemory(address, &_boot.lastHIObserved, sizeof(UInt32)) || _boot.lastHIObserved != value) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BOOT HI VERIFY FAILED addr=0x%08x expected=0x%08x observed=0x%08x\n",
                          address, value, _boot.lastHIObserved);
        return false;
    }
    ++_boot.hiVerified;
    return true;
}

bool Ath10kPCIDevice::verifyBootHIOptionsAfterDownload()
{
    if (!_boot.attempted || !_boot.configSucceeded || !_fwReadbackSucceeded || _boot.bmiClosed || _boot.rxOwned)
        return false;
    _boot.optionFinalRead = false;
    _boot.optionFinalVerified = false;
    _boot.optionBMICreditLimitAdded = false;
    _boot.optionAfterDownload = 0xffffffffu;
    _boot.optionChangedBits = 0;
    _boot.lastHIAddress = Ath10k::kBootHIOption;
    _boot.lastHIExpected = _boot.optionApplied;
    _boot.lastHIObserved = 0xffffffffu;
    if (!bmiReadMemory(Ath10k::kBootHIOption, &_boot.lastHIObserved, sizeof(UInt32))) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BOOT HI OPTION READ FAILED addr=0x%08x\n", Ath10k::kBootHIOption);
        return false;
    }
    _boot.optionFinalRead = true;
    _boot.optionAfterDownload = _boot.lastHIObserved;
    _boot.optionChangedBits = _boot.optionApplied ^ _boot.optionAfterDownload;
    if (!Ath10k::bootHIOptionMatchesAfterDownload(_boot.optionApplied, _boot.optionAfterDownload)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BOOT HI OPTION VERIFY FAILED applied=0x%08x observed=0x%08x changed=0x%08x allowed-add=0x%08x\n",
                          _boot.optionApplied, _boot.optionAfterDownload, _boot.optionChangedBits,
                          Ath10k::kBootHIOptionBMICreditLimit);
        return false;
    }
    _boot.optionFinalVerified = true;
    _boot.optionBMICreditLimitAdded = _boot.optionChangedBits == Ath10k::kBootHIOptionBMICreditLimit;
    ++_boot.hiVerified;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BOOT HI OPTION VERIFIED applied=0x%08x observed=0x%08x changed=0x%08x bmi-credit-limit-added=%s; target value preserved\n",
                      _boot.optionApplied, _boot.optionAfterDownload, _boot.optionChangedBits,
                      _boot.optionBMICreditLimitAdded ? "yes" : "no");
    return true;
}

bool Ath10kPCIDevice::writeBootHIWord(UInt32 address, UInt32 value)
{
    // Keep the board writer's range restriction intact. Boot configuration has
    // its own explicit word whitelist and cannot be used once CE1 is armed.
    if (!_boot.configAttempted || _boot.bmiClosed || _boot.rxOwned || !_bmiBoardPrereqSucceeded || !Ath10k::isBootHIWord(address))
        return false;
    _boot.lastHIAddress = address;
    _boot.lastHIExpected = value;
    _boot.lastHIObserved = 0xffffffffu;
    Ath10k::BMIWriteMemoryRequest request {};
    UInt32 consumed = 0;
    const UInt32 wireBytes = Ath10k::buildBMIWriteRequest(
        request, address, reinterpret_cast<const UInt8 *>(&value), sizeof(value), consumed);
    if (wireBytes != 16 || consumed != 4 || !bmiSendOnly(&request, wireBytes))
        return false;
    ++_boot.hiWrites;
    ++_bmiWriteMemoryTransactionCount;
    if (!verifyBootHIWord(address, value))
        return false;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BOOT HI VERIFIED addr=0x%08x value=0x%08x\n", address, value);
    return true;
}

bool Ath10kPCIDevice::configureBootHostInterest()
{
    if (_boot.configAttempted)
        return false;
    _boot.status = "host-interest-prerequisite-mismatch";
    if (!_bmiGetTargetInfoSucceeded || !_bmiBoardPrereqSucceeded || _bmiTransferUncertain || _ceDiagTransferUncertain || _dmaQuarantine || !payloadMatchesTarget() || !payload().boardAddressValid(_bmiBoardDataAddress) || _bmiBoardUploadAttempted)
        return false;
    _boot.configAttempted = true;
    _boot.status = "host-interest-config-failed";
    // Same order as ath10k_init_configure_target(), before board/OTP loading.
    if (!writeBootHIWord(Ath10k::kBootHIApp, Ath10k::kBootHTCProtocolVersion) || !bmiReadMemory(Ath10k::kBootHIOption, &_boot.optionBefore, sizeof(UInt32)) || _boot.optionBefore == 0xffffffffu)
        return false;
    _boot.optionApplied = _boot.optionBefore | Ath10k::kBootHIOptionBits;
    if (!writeBootHIWord(Ath10k::kBootHIOption, _boot.optionApplied) || !writeBootHIWord(Ath10k::kBootHIHostBE, 0) || !writeBootHIWord(Ath10k::kBootHIFWSwap, 0) || !writeBootHIWord(Ath10k::kBootHIPCIId, _deviceId))
        return false;
    _boot.configSucceeded = true;
    _boot.status = "host-interest-configured";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BOOT HI CONFIGURED protocol=%u option=0x%08x->0x%08x pci-id=0x%04x\n",
                      Ath10k::kBootHTCProtocolVersion, _boot.optionBefore, _boot.optionApplied, _deviceId);
    return true;
}

bool Ath10kPCIDevice::configureBootFirmwareDownload()
{
    if (!_boot.configSucceeded || _boot.downloadConfigAttempted || !_otpExecuteSucceeded || !_otpResultAccepted || _fwAttempted || _boot.bmiClosed || _bmiTransferUncertain || _dmaQuarantine)
        return false;
    _boot.downloadConfigAttempted = true;
    _boot.status = "skip-clock-config-failed";
    // Linux applies this only when firmware feature bit 9 is set. It is NOT
    // present in the shipped WLAN.RM.4.4.1-00309- container.
    if (payload().kSupportsSkipClockInit && !writeBootHIWord(Ath10k::kBootHISkipClock, 1))
        return false;
    _boot.downloadConfigSucceeded = true;
    _boot.status = "download-configured";
    return true;
}

bool Ath10kPCIDevice::finishBootHostInterest()
{
    if (!_boot.attempted || !_boot.configSucceeded || !_boot.downloadConfigSucceeded || !_fwReadbackSucceeded || _boot.bmiClosed || _boot.rxOwned)
        return false;
    // ath10k_init_uart() disables UART output after firmware download.
    if (!writeBootHIWord(Ath10k::kBootHISerial, 0))
        return false;
    _boot.uartDisabled = true;
    if (!verifyBootHIWord(Ath10k::kBootHIApp, Ath10k::kBootHTCProtocolVersion) || !verifyBootHIOptionsAfterDownload() || !verifyBootHIWord(Ath10k::kBootHIHostBE, 0) || !verifyBootHIWord(Ath10k::kBootHIFWSwap, 0) || !verifyBootHIWord(Ath10k::kBootHIPCIId, _deviceId) || (payload().kSupportsSkipClockInit && !verifyBootHIWord(Ath10k::kBootHISkipClock, 1)))
        return false;
    UInt32 board = 0, initialized = 0;
    if (!bmiReadMemory(Ath10k::kHostInterestBoardDataAddress, &board, sizeof(board)) || !bmiReadMemory(Ath10k::kHostInterestBoardDataInitAddress, &initialized, sizeof(initialized)) || board != _bmiBoardDataAddress || initialized != 1)
        return false;
    _boot.preDoneHIVerified = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BOOT HI FINAL VERIFIED writes=%u checks=%u UART=off board=0x%08x initialized=%u\n",
                      _boot.hiWrites, _boot.hiVerified, board, initialized);
    return true;
}

bool Ath10kPCIDevice::prepareHTCReadyReceive()
{
    const UInt32 ce = Ath10k::kBMICENumToHost;
    const UInt32 entries = Ath10k::kCEHostConfig[ce].dstEntries;
    if (!_boot.attempted || !_boot.preDoneHIVerified || !_boot.uartDisabled || _boot.rxOwned || _boot.rxPosted || _boot.bmiClosed || _bmiTransferUncertain || _dmaQuarantine || !_cePipesProgrammed)
        return false;
    Ath10k::CESnapshot before {};
    if (!Ath10k::readCESnapshot(_regs, ce, before) || !validateBMIPipeStructure(ce, before) || (before.ctrl1 & Ath10k::kCECtrl1DmaxMask) != Ath10k::kHTCReadyBufferBytes || before.dstWriteIndex >= entries || before.currentDstRead >= entries || before.dstWriteIndex != before.currentDstRead) {
        ATH10K_LOG_ERROR("boot", "htc-ready-ce-invalid ce=%u write=%u read=%u entries=%u ctrl1=0x%08x",
                         ce, before.dstWriteIndex, before.currentDstRead, entries, before.ctrl1);
        return false;
    }
    if (!_regs.read32(Ath10k::kQca6174RegisterLayout.fwIndicatorAddress, _boot.fwIndicator) || _boot.fwIndicator == 0xffffffffu) {
        ATH10K_LOG_ERROR("boot", "htc-ready-fw-indicator-read-failed value=0x%08x", _boot.fwIndicator);
        return false;
    }
    if (_boot.fwIndicator & Ath10k::kFwIndicatorEventPending) {
        _boot.firmwareCrash = true;
        ATH10K_LOG_ERROR("boot", "firmware-crash stage=htc-ready indicator=0x%08x", _boot.fwIndicator);
        return false;
    }
    if (!_htcReadyBuffer.allocated() && !_htcReadyBuffer.allocate(Ath10k::kHTCReadyBufferBytes, Ath10k::kCEDescriptorRingAlign, _dmaMapper)) {
        ATH10K_LOG_ERROR("boot", "htc-ready-buffer-allocation bytes=%u align=0x%x",
                         Ath10k::kHTCReadyBufferBytes, Ath10k::kCEDescriptorRingAlign);
        return false;
    }
    if (_htcReadyBuffer.length() != Ath10k::kHTCReadyBufferBytes)
        return false;
    bzero(_htcReadyBuffer.virtualAddress(), static_cast<size_t>(_htcReadyBuffer.length()));
    if (!_htcReadyBuffer.syncForDevice()) {
        ATH10K_LOG_ERROR("boot", "htc-ready-buffer-sync bytes=%u", Ath10k::kHTCReadyBufferBytes);
        return false;
    }
    _boot.rxSlot = before.dstWriteIndex;
    _boot.rxNext = Ath10k::ceRingNext(_boot.rxSlot, entries);
    _boot.rxRead = before.currentDstRead;
    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[ce].virtualAddress());
    auto *desc = &ring[_boot.rxSlot];
    bzero(desc, sizeof(*desc));
    desc->address = static_cast<UInt32>(_htcReadyBuffer.dmaAddress());
    OSSynchronizeIO();
    if (!_ceDstRings[ce].syncForDevice()) {
        ATH10K_LOG_ERROR("boot", "htc-ready-ring-sync ce=%u", ce);
        return false;
    }
    // Separate from BMI ownership: CE1 is now reserved for firmware HTC,
    // while CE0 still has exactly one remaining command (BMI_DONE).
    _boot.rxOwned = true;
    const UInt32 doorbell = Ath10k::ceBaseAddress(ce) + Ath10k::kCEDstWriteIndex;
    if (!_regs.write32(doorbell, _boot.rxNext) || !_regs.read32(doorbell, _boot.rxWrite) || _boot.rxWrite != _boot.rxNext) {
        ATH10K_LOG_ERROR("boot", "htc-ready-doorbell-failed ce=%u next=%u writeback=%u",
                         ce, _boot.rxNext, _boot.rxWrite);
        return false;
    }
    _boot.rxPosted = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: HTC READY RX ARMED CE1 slot=%u next=%u bytes=%u iovm=0x%08x fw-indicator=0x%08x\n",
                      _boot.rxSlot, _boot.rxNext, Ath10k::kHTCReadyBufferBytes,
                      static_cast<UInt32>(_htcReadyBuffer.dmaAddress()), _boot.fwIndicator);
    return true;
}

bool Ath10kPCIDevice::waitForHTCReady()
{
    const UInt32 ce = Ath10k::kBMICENumToHost;
    const UInt32 entries = Ath10k::kCEHostConfig[ce].dstEntries;
    if (!_boot.doneSent || !_boot.bmiClosed || !_boot.rxPosted || !_boot.rxOwned || _boot.rxCompleted || _boot.rxSlot >= entries || !_htcReadyBuffer.allocated())
        return false;
    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[ce].virtualAddress());
    const auto *desc = &ring[_boot.rxSlot];
    for (;;) {
        _boot.status = "htc-mmio-failed";
        OSSynchronizeIO();
        if (!_regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCECurrentDstRead, _boot.rxRead) || _boot.rxRead >= entries || (_boot.rxRead != _boot.rxSlot && _boot.rxRead != _boot.rxNext) || !_regs.read32(Ath10k::kQca6174RegisterLayout.fwIndicatorAddress, _boot.fwIndicator) || _boot.fwIndicator == 0xffffffffu)
            return false;
        if (_boot.fwIndicator & Ath10k::kFwIndicatorEventPending) {
            _boot.firmwareCrash = true;
            _boot.status = "firmware-crash-indicated";
            ATH10K_LOG_ERROR("boot", "firmware-crash stage=htc-ready-wait indicator=0x%08x ce1-read=%u next=%u waited-ms=%u",
                             _boot.fwIndicator, _boot.rxRead, _boot.rxNext, _boot.waitMs);
            return false;
        }
        _boot.status = "htc-ring-sync-failed";
        if (!_ceDstRings[ce].syncFromDevice())
            return false;
        _boot.rxBytes = desc->nbytes;
        if (_boot.rxBytes != 0)
            break; // Descriptor completion is authoritative, even if DRRI lags.
        if (_boot.waitMs >= Ath10k::kHTCReadyTimeoutMs) {
            _boot.timedOut = true;
            _boot.status = "htc-ready-timeout";
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: HTC READY TIMEOUT waited=%u ms CE1 w/r=%u/%u slot=%u bytes=%u fw-indicator=0x%08x\n",
                              _boot.waitMs, _boot.rxWrite, _boot.rxRead, _boot.rxSlot,
                              _boot.rxBytes, _boot.fwIndicator);
            return false;
        }
        IOSleep(Ath10k::kHTCReadyPollMs);
        _boot.waitMs += Ath10k::kHTCReadyPollMs;
    }
    _boot.rxCompleted = true;
    _boot.status = "htc-descriptor-invalid";
    if (desc->address != static_cast<UInt32>(_htcReadyBuffer.dmaAddress()) || _boot.rxBytes > _htcReadyBuffer.length())
        return false;
    _boot.status = "htc-buffer-sync-failed";
    if (!_htcReadyBuffer.syncFromDevice())
        return false;
    const auto *bytes = reinterpret_cast<const UInt8 *>(_htcReadyBuffer.virtualAddress());
    _boot.prefixBytes = _boot.rxBytes < sizeof(_boot.prefix) ? _boot.rxBytes : sizeof(_boot.prefix);
    bcopy(bytes, _boot.prefix, _boot.prefixBytes);
    char hex[sizeof(_boot.prefix) * 3 + 1] {};
    static const char digits[] = "0123456789abcdef";
    for (UInt32 i = 0; i < _boot.prefixBytes; ++i) {
        hex[i * 3] = digits[bytes[i] >> 4];
        hex[i * 3 + 1] = digits[bytes[i] & 15];
        hex[i * 3 + 2] = ' ';
    }
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: HTC READY RX bytes=%u waited=%u ms CE1 w/r=%u/%u prefix=%s\n",
                      _boot.rxBytes, _boot.waitMs, _boot.rxWrite, _boot.rxRead, hex);
    const char *error = Ath10k::parseHTCReady(bytes, _boot.rxBytes, _boot.ready);
    if (error) {
        _boot.parseError = error;
        _boot.status = "htc-ready-invalid";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: HTC READY INVALID reason=%s\n", error);
        return false;
    }
    _boot.readyValidated = true;
    _boot.status = "htc-ready-before-reset";
    ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: HTC READY VERIFIED credits=%u credit-size=%u endpoints=%u extended=%s version=%u bundle-max=%u alt-credit=%u\n",
                             _boot.ready.credits, _boot.ready.creditSize, _boot.ready.maxEndpoints,
                             _boot.ready.extended ? "yes" : "no", _boot.ready.version,
                             _boot.ready.maxBundleMessages, _boot.ready.altDataCreditSize);
    // Leave the completed descriptor and mapping untouched until reset.
    return true;
}

bool Ath10kPCIDevice::runFirmwareBootTest()
{
    if (_boot.attempted)
        return false;
    _boot.status = "boot-prerequisite-mismatch";
    if (!_boot.configSucceeded || !_boot.downloadConfigSucceeded || !_bmiBoardUploadSucceeded || !_bmiBoardReadbackSucceeded || !_bmiBoardInitVerified || !_otpExecuteSucceeded || !_otpResultAccepted || !_fwDownloadSucceeded || !_fwStreamClosed || !_fwPostBMIProbeSucceeded || !_fwReadbackSucceeded || _fwVerifiedSegments != payload().kFirmwareSegmentCount || _fwReadbackBytes != payload().kFirmwareSegmentDataBytes || _bmiTransferUncertain || _ceDiagTransferUncertain || _dmaQuarantine || _boot.bmiClosed || _boot.rxOwned)
        return false;
    _boot.attempted = true;
    _boot.status = "final-host-interest-failed";
    if (!finishBootHostInterest())
        return false;
    _boot.status = "htc-rx-prepare-failed";
    if (!prepareHTCReadyReceive())
        return false;
    _boot.status = "bmi-done-failed";
    const UInt32 command = Ath10k::kBMIDone;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI_DONE SUBMIT once; CE1 armed for HTC READY; further BMI commands will be blocked\n");
    if (!bmiSendOnly(&command, sizeof(command)))
        return false;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI_DONE CONSUMED by CE0; waiting up to %u ms for HTC READY\n",
                      Ath10k::kHTCReadyTimeoutMs);
    return waitForHTCReady();
}

