bool Ath10kPCIDevice::bmiTransportExchange(const void *request, UInt32 requestLength,
                                  void *response, UInt32 &responseLength)
{
    if (_bmiGetTargetInfoAttempted && !_bmiGetTargetInfoSucceeded && !_boot.attempted) {
        _bmiEvidenceEntered = true;
        _bmiEvidenceRequestLength = requestLength;
        _bmiEvidenceCondition = request && (requestLength == 4 && Ath10k::htcReadLE16(static_cast<const UInt8 *>(request)) == 8 && static_cast<const UInt8 *>(request)[2] == 0 && static_cast<const UInt8 *>(request)[3] == 0);
        if (request && requestLength == 4) {
            const auto *bytes = static_cast<const UInt8 *>(request);
            _bmiEvidenceCommand = static_cast<UInt32>(bytes[0]) | (static_cast<UInt32>(bytes[1]) << 8) | (static_cast<UInt32>(bytes[2]) << 16) | (static_cast<UInt32>(bytes[3]) << 24);
        }
    }
    const UInt32 txCE = Ath10k::kBMICENumToTarget;
    const UInt32 rxCE = Ath10k::kBMICENumToHost;

    if (!request || requestLength == 0 || requestLength > Ath10k::kBMIMaxDataSize || !response || responseLength == 0 || responseLength > Ath10k::kBMIResponseBufferSize || _bmiTransferUncertain || _dmaQuarantine || _boot.bmiClosed || _boot.rxOwned || !_cePipesProgrammed || !_wakeTargetCPUSucceeded || !_ceSrcRings[txCE].allocated() || !_ceDstRings[rxCE].allocated()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR invalid/not-ready req=%u resp-cap=%u\n",
                          requestLength, responseLength);
        return false;
    }

    if (!_bmiRequestBuffer.allocated() && !_bmiRequestBuffer.allocate(Ath10k::kBMIMaxDataSize, Ath10k::kCEDescriptorRingAlign, _dmaMapper)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR request DMA allocation failed\n");
        return false;
    }
    if (!_bmiResponseBuffer.allocated() && !_bmiResponseBuffer.allocate(Ath10k::kBMIResponseBufferSize, Ath10k::kCEDescriptorRingAlign, _dmaMapper)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR response DMA allocation failed\n");
        return false;
    }

    Ath10k::CESnapshot txBefore {};
    Ath10k::CESnapshot rxBefore {};
    _bmiPipeValidationAttempted = true;
    const bool txRead = Ath10k::readCESnapshot(_regs, txCE, txBefore);
    const bool rxRead = Ath10k::readCESnapshot(_regs, rxCE, rxBefore);
    const bool strictTx = txRead && verifyCopyEnginePipe(txCE, txBefore);
    const bool strictRx = rxRead && verifyCopyEnginePipe(rxCE, rxBefore);
    const bool structuralTx = txRead && validateBMIPipeStructure(txCE, txBefore);
    const bool structuralRx = rxRead && validateBMIPipeStructure(rxCE, rxBefore);

    _bmiPipeStrictValidationMismatch = !(strictTx && strictRx);
    _bmiPipeStructuralValidationSucceeded = structuralTx && structuralRx;

    if (!_fwReadbackInProgress)
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI CE0 post-wake snapshot structural=%s strict=%s "
                                                     "src=%08x/%u dst=%08x/%u ctrl1=%08x hostIE=%08x miscIE=%08x "
                                                     "wm=%08x/%08x idx=%u/%u,%u/%u\n",
                          structuralTx ? "PASS" : "FAIL", strictTx ? "PASS" : "MISMATCH",
                          txBefore.srcBase, txBefore.srcSize, txBefore.dstBase, txBefore.dstSize,
                          txBefore.ctrl1, txBefore.hostIE, txBefore.miscIE,
                          txBefore.srcWatermark, txBefore.dstWatermark,
                          txBefore.srcWriteIndex, txBefore.currentSrcRead,
                          txBefore.dstWriteIndex, txBefore.currentDstRead);
    if (!_fwReadbackInProgress)
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI CE1 post-wake snapshot structural=%s strict=%s "
                                                     "src=%08x/%u dst=%08x/%u ctrl1=%08x hostIE=%08x miscIE=%08x "
                                                     "wm=%08x/%08x idx=%u/%u,%u/%u\n",
                          structuralRx ? "PASS" : "FAIL", strictRx ? "PASS" : "MISMATCH",
                          rxBefore.srcBase, rxBefore.srcSize, rxBefore.dstBase, rxBefore.dstSize,
                          rxBefore.ctrl1, rxBefore.hostIE, rxBefore.miscIE,
                          rxBefore.srcWatermark, rxBefore.dstWatermark,
                          rxBefore.srcWriteIndex, rxBefore.currentSrcRead,
                          rxBefore.dstWriteIndex, rxBefore.currentDstRead);

    if (!structuralTx || !structuralRx) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE0/CE1 structural validation failed; no DMA submitted\n");
        return false;
    }
    if (_bmiPipeStrictValidationMismatch && !_fwReadbackInProgress) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: BMI CE0/CE1 NOTE strict diagnostic fields changed after target wake; "
                                                  "continuing because DMA-critical structure is intact (Linux-parity policy)\n");
    }

    const UInt32 txEntries = Ath10k::kCEHostConfig[txCE].srcEntries;
    const UInt32 rxEntries = Ath10k::kCEHostConfig[rxCE].dstEntries;
    if (txBefore.srcWriteIndex >= txEntries || txBefore.currentSrcRead >= txEntries || rxBefore.dstWriteIndex >= rxEntries || rxBefore.currentDstRead >= rxEntries || txBefore.srcWriteIndex != txBefore.currentSrcRead || rxBefore.dstWriteIndex != rxBefore.currentDstRead) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE0/CE1 not idle CE0=%u/%u CE1=%u/%u\n",
                          txBefore.srcWriteIndex, txBefore.currentSrcRead,
                          rxBefore.dstWriteIndex, rxBefore.currentDstRead);
        return false;
    }

    bzero(_bmiRequestBuffer.virtualAddress(), static_cast<size_t>(_bmiRequestBuffer.length()));
    bcopy(request, _bmiRequestBuffer.virtualAddress(), requestLength);
    bzero(_bmiResponseBuffer.virtualAddress(), static_cast<size_t>(_bmiResponseBuffer.length()));
    OSSynchronizeIO();
    if (!_bmiRequestBuffer.syncForDevice() || !_bmiResponseBuffer.syncForDevice()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR request/response syncForDevice failed\n");
        return false;
    }

    auto *txRing = reinterpret_cast<Ath10k::CEDescriptor32 *>(
        _ceSrcRings[txCE].virtualAddress());
    auto *rxRing = reinterpret_cast<Ath10k::CEDescriptor32 *>(
        _ceDstRings[rxCE].virtualAddress());
    const UInt32 txSlot = txBefore.srcWriteIndex;
    const UInt32 rxSlot = rxBefore.dstWriteIndex;
    const UInt32 txNext = Ath10k::ceRingNext(txSlot, txEntries);
    const UInt32 rxNext = Ath10k::ceRingNext(rxSlot, rxEntries);
    auto *txDesc = &txRing[txSlot];
    auto *rxDesc = &rxRing[rxSlot];
    bzero(txDesc, sizeof(*txDesc));
    bzero(rxDesc, sizeof(*rxDesc));

    if (_bmiEvidenceCondition && _deviceId == Ath10k::kQCA9377Device) {
        captureBMIROMEvidence(true);
        // CE7 may have posted a diagnostic DMA before failing. Never start a
        // BMI transaction if ownership of that transfer became uncertain.
        if (_ceDiagTransferUncertain || _dmaQuarantine)
            return false;
    }

    // Linux ath10k_pci_hif_exchange_bmi_msg() posts CE1 RX first, then CE0 TX.
    rxDesc->address = static_cast<UInt32>(_bmiResponseBuffer.dmaAddress());
    rxDesc->nbytes = 0;
    rxDesc->flags = 0;
    if (!_ceDstRings[rxCE].syncForDevice()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE1 destination ring syncForDevice failed\n");
        return false;
    }

    const UInt32 rxBase = Ath10k::ceBaseAddress(rxCE);
    // A posted RX buffer is device-owned even if the following TX fails.
    _bmiTransferUncertain = true;
    if (!_regs.write32(rxBase + Ath10k::kCEDstWriteIndex, rxNext) || !_regs.read32(rxBase + Ath10k::kCEDstWriteIndex, _bmiCE1DstWrite) || _bmiCE1DstWrite != rxNext) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE1 destination post failed readback=%u expected=%u\n",
                          _bmiCE1DstWrite, rxNext);
        return false;
    }

    txDesc->address = static_cast<UInt32>(_bmiRequestBuffer.dmaAddress());
    txDesc->nbytes = static_cast<UInt16>(requestLength);
    txDesc->flags = Ath10k::kQCA6174CEDescriptorMetadataAnonymous;
    OSSynchronizeIO();
    if (!_ceSrcRings[txCE].syncForDevice()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE0 source ring syncForDevice failed after CE1 post\n");
        return false;
    }

    const UInt32 txBase = Ath10k::ceBaseAddress(txCE);
    if (!_fwReadbackInProgress)
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI exchange SUBMIT CE1 dst-slot=%u next=%u resp-iovm=0x%08x; CE0 src-slot=%u next=%u req-iovm=0x%08x req-bytes=%u flags=0x%04x\n",
                          rxSlot, rxNext, static_cast<UInt32>(_bmiResponseBuffer.dmaAddress()),
                          txSlot, txNext, static_cast<UInt32>(_bmiRequestBuffer.dmaAddress()),
                          requestLength, txDesc->flags);

    // GET_TARGET_INFO contains no credentials. Observe only; never clear W1C
    // status, retry DMA, or interpret a failed read as a valid register value.
    if (requestLength == 4 && Ath10k::htcReadLE16(static_cast<const UInt8 *>(request)) == 8 && static_cast<const UInt8 *>(request)[2] == 0 && static_cast<const UInt8 *>(request)[3] == 0) {
        _bmiEvidenceCaptured[0] = true;
        UInt32 *descEvidence = _bmiEvidenceDescriptor[0];
        descEvidence[0] = txDesc->address;
        descEvidence[1] = txDesc->nbytes;
        descEvidence[2] = txDesc->flags;
        descEvidence[3] = rxDesc->address;
        descEvidence[4] = rxDesc->nbytes;
        descEvidence[5] = rxDesc->flags;
        const auto *wire = static_cast<const UInt8 *>(_bmiRequestBuffer.virtualAddress());
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI EVIDENCE pre-submit command=%02x %02x %02x %02x TX-desc addr=0x%08x bytes=%u flags=0x%04x RX-desc addr=0x%08x bytes=%u flags=0x%04x\n",
                          wire[0], wire[1], wire[2], wire[3], txDesc->address, txDesc->nbytes, txDesc->flags,
                          rxDesc->address, rxDesc->nbytes, rxDesc->flags);
        for (UInt32 ce = 0; ce < 2; ++ce) {
            Ath10k::CESnapshot snap {};
            const bool valid = Ath10k::readCESnapshot(_regs, ce, snap);
            UInt32 hostStatus = 0xffffffffu;
            const bool statusRead = _regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEHostIS, hostStatus);
            _bmiMiscStatus[0][ce] = 0xffffffffu;
            _bmiMiscRead[0][ce] = _regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEMiscIS, _bmiMiscStatus[0][ce]);
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI CE-fault pre-submit CE%u MISC_IS=0x%08x read=%s\n", ce, _bmiMiscStatus[0][ce], _bmiMiscRead[0][ce] ? "yes" : "no");
            UInt32 *ceEvidence = _bmiEvidenceCE[0][ce];
            ceEvidence[0] = valid ? 1u : 0u;
            ceEvidence[1] = statusRead ? 1u : 0u;
            ceEvidence[2] = snap.srcBase;
            ceEvidence[3] = snap.srcSize;
            ceEvidence[4] = snap.dstBase;
            ceEvidence[5] = snap.dstSize;
            ceEvidence[6] = snap.ctrl1;
            ceEvidence[7] = snap.command;
            ceEvidence[8] = snap.hostIE;
            ceEvidence[9] = hostStatus;
            ceEvidence[10] = snap.miscIE;
            ceEvidence[11] = snap.srcWatermark;
            ceEvidence[12] = snap.dstWatermark;
            ceEvidence[13] = snap.srcWriteIndex;
            ceEvidence[14] = snap.currentSrcRead;
            ceEvidence[15] = snap.dstWriteIndex;
            ceEvidence[16] = snap.currentDstRead;
            ceEvidence[17] = 0u;
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI EVIDENCE pre-submit CE%u valid=%s src=0x%08x/%u dst=0x%08x/%u ctrl1=0x%08x swap-src=%u swap-dst=%u command=0x%08x hostIE=0x%08x hostIS=0x%08x status-read=%s miscIE=0x%08x wm=0x%08x/0x%08x idx=%u/%u,%u/%u\n",
                              ce, valid ? "yes" : "no", snap.srcBase, snap.srcSize, snap.dstBase, snap.dstSize, snap.ctrl1,
                              !!(snap.ctrl1 & Ath10k::kCECtrl1SrcByteSwapMask), !!(snap.ctrl1 & Ath10k::kCECtrl1DstByteSwapMask),
                              snap.command, snap.hostIE, hostStatus, statusRead ? "yes" : "no", snap.miscIE, snap.srcWatermark, snap.dstWatermark,
                              snap.srcWriteIndex, snap.currentSrcRead, snap.dstWriteIndex, snap.currentDstRead);
        }
    }
    if (!_regs.write32(txBase + Ath10k::kCESrcWriteIndex, txNext)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE0 source submit failed\n");
        return false;
    }
    _bmiTransferUncertain = true;
    OSSynchronizeIO();
    if (!_regs.read32(txBase + Ath10k::kCESrcWriteIndex, _bmiCE0SrcWrite) || _bmiCE0SrcWrite != txNext) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE0 source write-index did not latch; DMA state UNCERTAIN\n");
        return false;
    }

    UInt32 waitedUs = 0;
    bool txDone = false;
    bool rxDone = false;
    UInt16 completedBytes = 0;
    UInt32 srcRead = 0xffffffffu;
    UInt32 dstRead = 0xffffffffu;

    while (waitedUs <= Ath10k::kBMICommunicationTimeoutUs) {
        OSSynchronizeIO();
        if (!_regs.read32(txBase + Ath10k::kCECurrentSrcRead, srcRead) || !_regs.read32(rxBase + Ath10k::kCECurrentDstRead, dstRead)) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR cannot poll CE0/CE1 read indices; DMA state UNCERTAIN\n");
            return false;
        }
        if (!_ceDstRings[rxCE].syncFromDevice()) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR CE1 destination ring syncFromDevice failed; DMA state UNCERTAIN\n");
            return false;
        }

        completedBytes = rxDesc->nbytes;
        txDone = ((srcRead & (txEntries - 1u)) == txNext);

        // Linux ath10k's completed receive path treats a non-zero nbytes in
        // the destination descriptor as the completion condition. It does not
        // require DRRI to have advanced first; in fact the CE code explicitly
        // handles ordering races between the index and descriptor update.
        // Keep DRRI as telemetry, but don't make it a false-negative gate.
        rxDone = completedBytes != 0;
        if (txDone && rxDone)
            break;

        if (waitedUs == Ath10k::kBMICommunicationTimeoutUs)
            break;
        const UInt32 step = (Ath10k::kBMICommunicationTimeoutUs - waitedUs < Ath10k::kBMIPollIntervalUs)
            ? (Ath10k::kBMICommunicationTimeoutUs - waitedUs)
            : Ath10k::kBMIPollIntervalUs;
        if (step == 0)
            break;
        if (step >= 1000 && (step % 1000u) == 0)
            IOSleep(step / 1000u);
        else
            IODelay(step);
        waitedUs += step;
    }

    _bmiWaitUs = waitedUs;
    _bmiCE0SrcRead = srcRead;
    _bmiCE1DstRead = dstRead;
    _bmiCompletedBytes = completedBytes;

    if (!txDone || !rxDone) {
        _bmiTimedOut = true;
        // GET_TARGET_INFO contains no credentials. Observe only; never clear W1C
        // status, retry DMA, or interpret a failed read as a valid register value.
        if (requestLength == 4 && Ath10k::htcReadLE16(static_cast<const UInt8 *>(request)) == 8 && static_cast<const UInt8 *>(request)[2] == 0 && static_cast<const UInt8 *>(request)[3] == 0) {
            _bmiEvidenceCaptured[1] = true;
            UInt32 *descEvidence = _bmiEvidenceDescriptor[1];
            descEvidence[0] = txDesc->address;
            descEvidence[1] = txDesc->nbytes;
            descEvidence[2] = txDesc->flags;
            descEvidence[3] = rxDesc->address;
            descEvidence[4] = rxDesc->nbytes;
            descEvidence[5] = rxDesc->flags;
            const auto *wire = static_cast<const UInt8 *>(_bmiRequestBuffer.virtualAddress());
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI EVIDENCE timeout command=%02x %02x %02x %02x TX-desc addr=0x%08x bytes=%u flags=0x%04x RX-desc addr=0x%08x bytes=%u flags=0x%04x\n",
                              wire[0], wire[1], wire[2], wire[3], txDesc->address, txDesc->nbytes, txDesc->flags,
                              rxDesc->address, rxDesc->nbytes, rxDesc->flags);
            for (UInt32 ce = 0; ce < 2; ++ce) {
                Ath10k::CESnapshot snap {};
                const bool valid = Ath10k::readCESnapshot(_regs, ce, snap);
                UInt32 hostStatus = 0xffffffffu;
                const bool statusRead = _regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEHostIS, hostStatus);
                _bmiMiscStatus[1][ce] = 0xffffffffu;
                _bmiMiscRead[1][ce] = _regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEMiscIS, _bmiMiscStatus[1][ce]);
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI CE-fault timeout CE%u MISC_IS=0x%08x read=%s\n", ce, _bmiMiscStatus[1][ce], _bmiMiscRead[1][ce] ? "yes" : "no");
                UInt32 *ceEvidence = _bmiEvidenceCE[1][ce];
                ceEvidence[0] = valid ? 1u : 0u;
                ceEvidence[1] = statusRead ? 1u : 0u;
                ceEvidence[2] = snap.srcBase;
                ceEvidence[3] = snap.srcSize;
                ceEvidence[4] = snap.dstBase;
                ceEvidence[5] = snap.dstSize;
                ceEvidence[6] = snap.ctrl1;
                ceEvidence[7] = snap.command;
                ceEvidence[8] = snap.hostIE;
                ceEvidence[9] = hostStatus;
                ceEvidence[10] = snap.miscIE;
                ceEvidence[11] = snap.srcWatermark;
                ceEvidence[12] = snap.dstWatermark;
                ceEvidence[13] = snap.srcWriteIndex;
                ceEvidence[14] = snap.currentSrcRead;
                ceEvidence[15] = snap.dstWriteIndex;
                ceEvidence[16] = snap.currentDstRead;
                ceEvidence[17] = 0u;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI EVIDENCE timeout CE%u valid=%s src=0x%08x/%u dst=0x%08x/%u ctrl1=0x%08x swap-src=%u swap-dst=%u command=0x%08x hostIE=0x%08x hostIS=0x%08x status-read=%s miscIE=0x%08x wm=0x%08x/0x%08x idx=%u/%u,%u/%u\n",
                                  ce, valid ? "yes" : "no", snap.srcBase, snap.srcSize, snap.dstBase, snap.dstSize, snap.ctrl1,
                                  !!(snap.ctrl1 & Ath10k::kCECtrl1SrcByteSwapMask), !!(snap.ctrl1 & Ath10k::kCECtrl1DstByteSwapMask),
                                  snap.command, snap.hostIE, hostStatus, statusRead ? "yes" : "no", snap.miscIE, snap.srcWatermark, snap.dstWatermark,
                                  snap.srcWriteIndex, snap.currentSrcRead, snap.dstWriteIndex, snap.currentDstRead);
            }
        }

        // Read-only evidence: never retry a command with uncertain DMA ownership.
        const auto &layout = Ath10k::kQca6174RegisterLayout;
        const bool wakeRead = _regs.read32(Ath10k::socWakeOffset(layout), _bmiWakeAtTimeout);
        const bool rtcRead = _regs.read32(Ath10k::rtcStateOffset(layout), _bmiRTCAtTimeout);
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI timeout wake-evidence SOC_WAKE=0x%08x read=%s RTC_STATE=0x%08x read=%s awake=%s\n",
                          _bmiWakeAtTimeout, wakeRead ? "yes" : "no", _bmiRTCAtTimeout, rtcRead ? "yes" : "no",
                          rtcRead && Ath10k::rtcStateValue(_bmiRTCAtTimeout) == layout.rtcStateValueOn ? "yes" : "no");
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange TIMEOUT waited=%u us CE0 src-w/r=%u/%u expected=%u CE1 dst-w/r=%u/%u posted=%u completed=%u; DMA state UNCERTAIN\n",
                          waitedUs, _bmiCE0SrcWrite, srcRead, txNext,
                          _bmiCE1DstWrite, dstRead, rxNext, completedBytes);
        if (_bmiEvidenceCondition)
            captureBMIROMEvidence();
        return false;
    }

    // Hardware consumed both descriptors. From here the transaction is no
    // longer in flight; data-integrity failures can be handled by reset cleanup.
    _bmiTransferUncertain = false;

    if (completedBytes > responseLength || completedBytes > _bmiResponseBuffer.length()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR response too large completed=%u capacity=%u\n",
                          completedBytes, responseLength);
        return false;
    }
    if (!_bmiResponseBuffer.syncFromDevice()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR response syncFromDevice failed after completion\n");
        return false;
    }

    bcopy(_bmiResponseBuffer.virtualAddress(), response, completedBytes);
    responseLength = completedBytes;

    // Clear completion metadata before any later ring reuse.
    txDesc->nbytes = 0;
    rxDesc->nbytes = 0;
    OSSynchronizeIO();
    if (!_ceSrcRings[txCE].syncForDevice() || !_ceDstRings[rxCE].syncForDevice()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI exchange ERROR descriptor cleanup sync failed after safe completion\n");
        return false;
    }

    if (!_fwReadbackInProgress)
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI exchange COMPLETE req=%u resp=%u waited=%u us CE0 src-r=%u CE1 dst-r=%u\n",
                          requestLength, responseLength, waitedUs, srcRead, dstRead);
    return true;
}

// Diagnostic only: separate CE7 buffers; CE0/CE1 ownership remains uncertain.
// Read only the bounded ROM descriptor and its 12-byte metadata buffer, with
// confirmation reads. Never retry CE7 after failure, alter a BMI
// doorbell, reset a ring, or reinterpret these bytes as CPU execution proof.
void Ath10kPCIDevice::captureBMIROMEvidence(bool beforeSubmit)
{
    if (beforeSubmit) {
        _bmiROMPreStatus = 1;
        _bmiROMPreStable = false;
        if (_deviceId != Ath10k::kQCA9377Device || !_cePipesProgrammed || _ceDiagTransferUncertain || _dmaQuarantine || _boot.attempted)
            return;
        Ath10k::CESnapshot snap {};
        UInt32 core = 0;
        const auto &layout = Ath10k::kQca6174RegisterLayout;
        if (!Ath10k::readCESnapshot(_regs, 0, snap) || snap.dstSize != 32 || snap.currentDstRead >= 32 || !_regs.read32(Ath10k::socCoreOffset(layout, Ath10k::kCoreCtrlAddress), core) || core == 0xffffffffu)
            return;
        const UInt32 window = (core & 0x7ffu) << 21;
        auto cpuAddress = [window](UInt32 address, UInt32 bytes, UInt32 &cpu) -> bool {
            if (address >= 0x00400000u && address < 0x00500000u)
                cpu = address;
            else if ((address & 0xfff00000u) == (window | 0x00100000u))
                cpu = 0x00400000u | (address & 0x000fffffu);
            else
                return false;
            return !(cpu & 3u) && bytes <= 0x00500000u - cpu;
        };
        UInt32 ring = 0;
        if (!cpuAddress(snap.dstBase, 32u * 8u, ring)) {
            _bmiROMPreStatus = 2;
            return;
        }
        _bmiROMPreDescriptorCPU = ring + snap.currentDstRead * 8u;
        UInt8 desc[8] {}, confirm[8] {}, words[12] {}, again[12] {};
        _bmiROMPreStatus = 3;
        if (!ce7DiagnosticRead(_bmiROMPreDescriptorCPU, desc, sizeof(desc)))
            return;
        const UInt32 address = Ath10k::connLE32(desc);
        if (!cpuAddress(address, sizeof(words), _bmiROMPreBufferCPU)) {
            _bmiROMPreStatus = 2;
            return;
        }
        if (!ce7DiagnosticRead(_bmiROMPreBufferCPU, words, sizeof(words)) || !ce7DiagnosticRead(_bmiROMPreDescriptorCPU, confirm, sizeof(confirm)) || !ce7DiagnosticRead(_bmiROMPreBufferCPU, again, sizeof(again)))
            return;
        Ath10k::CESnapshot after {};
        _bmiROMPreStable = !memcmp(desc, confirm, sizeof(desc)) && !memcmp(words, again, sizeof(words)) && Ath10k::readCESnapshot(_regs, 0, after) && after.dstBase == snap.dstBase && after.dstSize == 32 && after.currentDstRead == snap.currentDstRead;
        for (UInt32 i = 0; i < 3; ++i)
            _bmiROMPreWords[i] = Ath10k::connLE32(words + 4 * i);
        _bmiROMPreStatus = _bmiROMPreStable ? 4 : 5;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI ROM pre-submit status=%u desc-cpu=0x%08x buffer-cpu=0x%08x words=%08x/%08x/%08x stable=%s; no BMI submitted yet\n",
                          _bmiROMPreStatus, _bmiROMPreDescriptorCPU, _bmiROMPreBufferCPU, _bmiROMPreWords[0], _bmiROMPreWords[1], _bmiROMPreWords[2], _bmiROMPreStable ? "yes" : "no");
        return;
    }
    _bmiROMStatus = 1; // skipped unless every eligibility check passes
    if (_deviceId != Ath10k::kQCA9377Device || !_bmiTimedOut || !_bmiEvidenceCaptured[0] || !_bmiEvidenceCaptured[1] || !_cePipesProgrammed || _ceDiagTransferUncertain || _dmaQuarantine || _boot.attempted)
        return;
    const UInt32 *pre = _bmiEvidenceCE[0][0];
    const UInt32 *now = _bmiEvidenceCE[1][0];
    if (!pre[0] || !now[0] || now[5] != 32 || pre[5] != 32 || now[4] != pre[4] || pre[16] >= 32 || now[16] >= 32 || now[16] != ((pre[16] + 1u) & 31u) || now[13] != now[14] || _bmiEvidenceDescriptor[1][4] != 0)
        return;
    const auto &layout = Ath10k::kQca6174RegisterLayout;
    _bmiROMCoreRead = _regs.read32(Ath10k::socCoreOffset(layout, Ath10k::kCoreCtrlAddress), _bmiROMCore);
    _bmiROMFWRead = _regs.read32(layout.fwIndicatorAddress, _bmiROMFW);
    if (!_bmiROMCoreRead || _bmiROMCore == 0xffffffffu) {
        _bmiROMStatus = 2;
        return;
    }
    const UInt32 window = (_bmiROMCore & 0x7ffu) << 21;
    // Only the directly accessible DRAM alias documented by Linux hw.c.
    // No CPU_ADDR_MSB programming or arbitrary target pointer traversal.
    auto cpuAddress = [window](UInt32 address, UInt32 bytes, UInt32 &cpu) -> bool {
        if (address >= 0x00400000u && address < 0x00500000u)
            cpu = address;
        else if ((address & 0xfff00000u) == (window | 0x00100000u))
            cpu = 0x00400000u | (address & 0x000fffffu);
        else
            return false;
        return (cpu & 3u) == 0 && bytes <= 0x00500000u - cpu;
    };
    UInt32 ringCPU = 0;
    if (!cpuAddress(now[4], 32u * 8u, ringCPU)) {
        _bmiROMStatus = 3;
        return;
    }
    _bmiROMSlot = (now[16] + 31u) & 31u;
    _bmiROMDescriptorCPU = ringCPU + _bmiROMSlot * 8u;
    UInt8 descriptor[8] {}, confirm[8] {}, word[12] {}, wordConfirm[12] {};
    ++_bmiROMReadCount;
    if (!ce7DiagnosticRead(_bmiROMDescriptorCPU, descriptor, sizeof(descriptor))) {
        _bmiROMStatus = 4;
        return;
    }
    auto le32 = [](const UInt8 *p) -> UInt32 {
        return static_cast<UInt32>(p[0]) | (static_cast<UInt32>(p[1]) << 8) | (static_cast<UInt32>(p[2]) << 16) | (static_cast<UInt32>(p[3]) << 24);
    };
    _bmiROMDescriptorAddress = le32(descriptor);
    _bmiROMDescriptorBytes = Ath10k::htcReadLE16(descriptor + 4);
    _bmiROMDescriptorFlags = Ath10k::htcReadLE16(descriptor + 6);
    if (_bmiROMDescriptorBytes != 4 || !cpuAddress(_bmiROMDescriptorAddress, sizeof(word), _bmiROMBufferCPU)) {
        _bmiROMStatus = 5;
        return;
    }
    ++_bmiROMReadCount;
    if (!ce7DiagnosticRead(_bmiROMBufferCPU, word, sizeof(word))) {
        _bmiROMStatus = 6;
        return;
    }
    _bmiROMWord = le32(word);
    _bmiROMVersion = le32(word + 4);
    _bmiROMType = le32(word + 8);
    ++_bmiROMReadCount;
    if (!ce7DiagnosticRead(_bmiROMDescriptorCPU, confirm, sizeof(confirm))) {
        _bmiROMStatus = 7;
        return;
    }
    ++_bmiROMReadCount;
    if (!ce7DiagnosticRead(_bmiROMBufferCPU, wordConfirm, sizeof(wordConfirm))) {
        _bmiROMStatus = 7;
        return;
    }
    Ath10k::CESnapshot after {};
    _bmiROMStable = memcmp(word, wordConfirm, sizeof(word)) == 0 && Ath10k::readCESnapshot(_regs, 0, after) && after.dstBase == now[4] && after.dstSize == now[5] && after.currentDstRead == now[16] && after.currentSrcRead == now[14] && memcmp(descriptor, confirm, sizeof(descriptor)) == 0;
    _bmiROMResponseCandidate = _bmiROMStable && _bmiROMWord == 12 && _bmiROMVersion == 0x05020001 && _bmiROMType == 8;
    const UInt32 *pre1 = _bmiEvidenceCE[0][1], *now1 = _bmiEvidenceCE[1][1];
    UInt32 sourceCPU = 0;
    if (_bmiROMStable && pre1[0] && now1[0] && pre1[2] == now1[2] && pre1[3] == 32 && now1[3] == 32 && pre1[13] == now1[13] && pre1[14] == now1[14] && now1[13] < 32 && now1[13] == now1[14] && cpuAddress(now1[2], 32 * 8, sourceCPU)) {
        _bmiROMCE1DescriptorCPU = sourceCPU + now1[13] * 8;
        UInt8 source[8] {}, sourceConfirm[8] {};
        ++_bmiROMReadCount;
        if (!ce7DiagnosticRead(_bmiROMCE1DescriptorCPU, source, sizeof(source))) {
            _bmiROMStatus = 9;
            return;
        }
        _bmiROMCE1Address = le32(source);
        _bmiROMCE1Bytes = Ath10k::htcReadLE16(source + 4);
        _bmiROMCE1Flags = Ath10k::htcReadLE16(source + 6);
        ++_bmiROMReadCount;
        if (!ce7DiagnosticRead(_bmiROMCE1DescriptorCPU, sourceConfirm, sizeof(sourceConfirm))) {
            _bmiROMStatus = 9;
            return;
        }
        Ath10k::CESnapshot after1 {};
        _bmiROMCE1Stable = memcmp(source, sourceConfirm, sizeof(source)) == 0 && Ath10k::readCESnapshot(_regs, 1, after1) && after1.srcBase == now1[2] && after1.srcSize == 32 && after1.srcWriteIndex == now1[13] && after1.currentSrcRead == now1[14];
    }
    _bmiROMStatus = _bmiROMStable ? 8u : 7u;
    const bool matched = _bmiROMPreStable && _bmiROMPreDescriptorCPU == _bmiROMDescriptorCPU && _bmiROMPreBufferCPU == _bmiROMBufferCPU;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI ROM before/after comparable=%s changed=%s; response candidate remains diagnostic only\n",
                      matched ? "yes" : "no", matched && (_bmiROMPreWords[0] != _bmiROMWord || _bmiROMPreWords[1] != _bmiROMVersion || _bmiROMPreWords[2] != _bmiROMType) ? "yes" : "no");
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI ROM response candidate=%s length=%u version=0x%08x type=%u CE1-slot-cpu=0x%08x addr=0x%08x bytes=%u flags=0x%04x stable=%s; BMI remains failed\n",
                      _bmiROMResponseCandidate ? "yes" : "no", _bmiROMWord, _bmiROMVersion, _bmiROMType, _bmiROMCE1DescriptorCPU,
                      _bmiROMCE1Address, _bmiROMCE1Bytes, _bmiROMCE1Flags, _bmiROMCE1Stable ? "yes" : "no");
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: BMI ROM evidence status=%u desc-cpu=0x%08x slot=%u buffer-cpu=0x%08x bytes=%u word=0x%08x stable=%s; diagnostic read only\n",
                      _bmiROMStatus, _bmiROMDescriptorCPU, _bmiROMSlot, _bmiROMBufferCPU,
                      _bmiROMDescriptorBytes, _bmiROMWord, _bmiROMStable ? "yes" : "no");
}

