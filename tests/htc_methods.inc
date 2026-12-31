bool Ath10kPCIDevice::htcRepostRuntimeReceive()
{
    const UInt32 ce = Ath10k::kBMICENumToHost;
    const UInt32 entries = Ath10k::kCEHostConfig[ce].dstEntries;
    _wmiLive.ce1RepostRetryable = false;
    if (_ce1RxPool.active() || !_runtimeActive || !_runtimeCE1Armed || !_htcReadyBuffer.allocated() || !_ceDstRings[ce].allocated() || entries == 0 || _runtimeRxSlot >= entries || _runtimeRxNext >= entries) {
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-repost-prerequisite pool=%u active=%u armed=%u slot=%u next=%u entries=%u",
                            _ce1RxPool.active(), _runtimeActive, _runtimeCE1Armed, _runtimeRxSlot, _runtimeRxNext, entries);
        return false;
    }

    Ath10k::CESnapshot snapshot {};
    if (!Ath10k::readCESnapshot(_regs, ce, snapshot) || !validateBMIPipeStructure(ce, snapshot) || snapshot.dstWriteIndex >= entries || snapshot.currentDstRead >= entries || snapshot.dstWriteIndex != _runtimeRxNext) {
        _wmiLive.ce1RepostRetryable = true;
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-repost-state ce=%u write=%u expected-next=%u read=%u entries=%u",
                            ce, snapshot.dstWriteIndex, _runtimeRxNext, snapshot.currentDstRead, entries);
        return false;
    }

    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(
        _ceDstRings[ce].virtualAddress());
    if (!_ceDstRings[ce].syncFromDevice() || ring[_runtimeRxSlot].nbytes == 0 || ring[_runtimeRxSlot].address != static_cast<UInt32>(_htcReadyBuffer.dmaAddress())) {
        _wmiLive.ce1RepostRetryable = true;
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-repost-descriptor slot=%u nbytes=%u address=0x%08x expected=0x%08x",
                            _runtimeRxSlot, ring[_runtimeRxSlot].nbytes, ring[_runtimeRxSlot].address,
                            static_cast<UInt32>(_htcReadyBuffer.dmaAddress()));
        return false;
    }

    // The just-completed descriptor is no longer device-owned. The next
    // descriptor is posted at CE's current write index, matching the same
    // one-buffer-at-a-time discipline used by the validated READY path.
    if (_runtimeRxSlot < entries) {
        ring[_runtimeRxSlot].nbytes = 0;
        ring[_runtimeRxSlot].flags = 0;
    }
    const UInt32 slot = snapshot.dstWriteIndex;
    const UInt32 next = Ath10k::ceRingNext(slot, entries);
    auto *desc = &ring[slot];
    bzero(desc, sizeof(*desc));
    desc->address = static_cast<UInt32>(_htcReadyBuffer.dmaAddress());
    bzero(_htcReadyBuffer.virtualAddress(),
          static_cast<size_t>(_htcReadyBuffer.length()));
    OSSynchronizeIO();
    if (!_htcReadyBuffer.syncForDevice() || !_ceDstRings[ce].syncForDevice()) {
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-repost-sync slot=%u bytes=%llu", slot,
                            static_cast<unsigned long long>(_htcReadyBuffer.length()));
        return false;
    }

    const UInt32 base = Ath10k::ceBaseAddress(ce);
    const UInt32 doorbell = base + Ath10k::kCEDstWriteIndex;
    UInt32 writeback = 0xffffffffu;
    if (!_regs.write32(doorbell, next) || !_regs.read32(doorbell, writeback) || writeback != next) {
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-repost-doorbell next=%u writeback=%u", next, writeback);
        return false;
    }

    _runtimeRxSlot = slot;
    _runtimeRxNext = next;
    _runtimeLastCE1Read = snapshot.currentDstRead;
    _runtimeLastCE1Write = writeback;
    ++_runtimeRxPostedCount;
    ++_runtimeRxReplenishedCount;
    return true;
}

bool Ath10kPCIDevice::armCE1RxPool()
{
    const UInt32 ce = Ath10k::kBMICENumToHost;
    const UInt32 entries = Ath10k::kCEHostConfig[ce].dstEntries;
    _ce1RxPool.stop();

    // 只有单 Buffer 路径的持久状态完全一致时才启动池。任何不一致都退回
    // 已验证的单 Buffer 接收，而不是猜测 ring 状态。
    if (!_runtimeActive || !_runtimeCE1Armed || !_htcReadyBuffer.allocated() ||
        !_ceDstRings[ce].allocated() || entries == 0 ||
        _runtimeRxSlot >= entries ||
        _runtimeRxNext != Ath10k::ceRingNext(_runtimeRxSlot, entries)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: CE1 RX pool skipped: single-buffer state inconsistent active=%u armed=%u slot=%u next=%u entries=%u\n",
                          _runtimeActive, _runtimeCE1Armed, _runtimeRxSlot, _runtimeRxNext, entries);
        return true;
    }

    bool allocated = true;
    // index 0 由 _htcReadyBuffer 承担，其余 index 使用独立 Buffer。
    for (UInt32 i = 1; i < kCE1RxPoolSize; ++i) {
        if (!_ce1RxPoolBuffers[i].allocated() &&
            !_ce1RxPoolBuffers[i].allocate(Ath10k::kHTCReadyBufferBytes,
                                          Ath10k::kCEDescriptorRingAlign,
                                          _dmaMapper)) {
            allocated = false;
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: CE1 RX pool buffer %u allocation failed (%s); keeping single-buffer receive\n",
                              i, _ce1RxPoolBuffers[i].allocationFailure());
            break;
        }
    }
    // ordinal 0 是引导阶段已投递的 HTC READY Buffer，池只需补投其余 Buffer。
    if (!allocated || !_ce1RxPool.start(entries, kCE1RxPoolSize, _runtimeRxSlot, 1)) {
        _ce1RxPool.stop();
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: CE1 RX pool unavailable entries=%u capacity=%u; keeping single-buffer receive\n",
                          entries, kCE1RxPoolSize);
        return true;
    }

    bool retryable = false;
    if (!flushCE1RxPool(retryable)) {
        // 描述符可能已部分写入；此时继续运行会破坏 CE1 所有权，必须停止。
        _ce1RxPool.stop();
        ATH10K_LOG_ERROR("wmi", "ce1-pool-post-failed retryable=%u entries=%u batch=%u",
                         retryable, entries, kCE1RxPoolSize);
        return false;
    }
    _runtimeRxSlot = _ce1RxPool.consumerSlot();
    _runtimeRxNext = _ce1RxPool.writeSlot();
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: CE1 RX pool ACTIVE buffers=%u entries=%u base-slot=%u write-slot=%u batch=%u\n",
                      kCE1RxPoolSize, entries, _ce1RxPool.baseSlot(),
                      _ce1RxPool.writeSlot(), kCE1RxRepostBatch);
    return true;
}

bool Ath10kPCIDevice::flushCE1RxPool(bool &retryable)
{
    retryable = false;
    const UInt32 ce = Ath10k::kBMICENumToHost;
    const UInt32 entries = Ath10k::kCEHostConfig[ce].dstEntries;
    if (!_ce1RxPool.active() || !_runtimeActive || !_runtimeCE1Armed ||
        !_ceDstRings[ce].allocated() || entries == 0) {
        _ce1RxPool.failPost(false);
        return false;
    }
    const UInt32 count = _ce1RxPool.toPost();
    if (count == 0)
        return true;

    // 批量投递前必须确认 ring 仍停在上次 doorbell 的位置；否则设备可能
    // 正在消费我们尚未感知的描述符，此时改写 ring 会破坏所有权。
    Ath10k::CESnapshot snapshot {};
    if (!Ath10k::readCESnapshot(_regs, ce, snapshot) ||
        !validateBMIPipeStructure(ce, snapshot) ||
        snapshot.dstWriteIndex >= entries || snapshot.currentDstRead >= entries ||
        snapshot.dstWriteIndex != _ce1RxPool.writeSlot()) {
        retryable = true;
        _ce1RxPool.failPost(true);
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-pool-state write=%u expected=%u read=%u entries=%u",
                            snapshot.dstWriteIndex, _ce1RxPool.writeSlot(),
                            snapshot.currentDstRead, entries);
        return false;
    }

    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(
        _ceDstRings[ce].virtualAddress());
    UInt32 ordinal = _ce1RxPool.postedTotal();
    UInt32 slot = _ce1RxPool.writeSlot();
    for (UInt32 i = 0; i < count; ++i) {
        auto &buffer = ce1RxBuffer(_ce1RxPool.bufferOf(ordinal));
        bzero(buffer.virtualAddress(), static_cast<size_t>(buffer.length()));
        if (!buffer.syncForDevice()) {
            _ce1RxPool.failPost(false);
            ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-pool-sync ordinal=%u slot=%u", ordinal, slot);
            return false;
        }
        auto *desc = &ring[slot];
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(buffer.dmaAddress());
        slot = Ath10k::ceRingNext(slot, entries);
        ++ordinal;
    }
    OSSynchronizeIO();
    if (!_ceDstRings[ce].syncForDevice()) {
        _ce1RxPool.failPost(false);
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-pool-ring-sync count=%u", count);
        return false;
    }

    // 一次 doorbell 覆盖整批描述符（与 Linux ath10k CE 的 wmptr 语义一致）。
    const UInt32 doorbell = Ath10k::ceBaseAddress(ce) + Ath10k::kCEDstWriteIndex;
    UInt32 writeback = 0xffffffffu;
    if (!_regs.write32(doorbell, slot) || !_regs.read32(doorbell, writeback) || writeback != slot) {
        _ce1RxPool.failPost(false);
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce1-pool-doorbell next=%u writeback=%u count=%u",
                            slot, writeback, count);
        return false;
    }
    if (!_ce1RxPool.commitPost(count, Ath10k::uptimeNS())) {
        _ce1RxPool.failPost(false);
        return false;
    }
    _runtimeRxNext = _ce1RxPool.writeSlot();
    _runtimeLastCE1Write = writeback;
    _runtimeLastCE1Read = snapshot.currentDstRead;
    _runtimeRxPostedCount += count;
    _runtimeRxReplenishedCount += count;
    return true;
}

bool Ath10kPCIDevice::htcSubmitControlFrame(const UInt8 *request,
                                            UInt32 requestBytes,
                                            bool expectResponse,
                                            UInt16 expectedMessageId,
                                            UInt8 *response,
                                            UInt32 &responseBytes)
{
    const UInt32 txCE = Ath10k::kBMICENumToTarget;
    const UInt32 rxCE = Ath10k::kBMICENumToHost;
    const UInt32 txEntries = Ath10k::kCEHostConfig[txCE].srcEntries;
    const UInt32 rxEntries = Ath10k::kCEHostConfig[rxCE].dstEntries;
    const UInt32 responseCapacity = responseBytes;
    responseBytes = 0;
    _htcStatus = "control-prerequisite-mismatch";
    _htcControlLastWaitMs = 0;
    _htcControlLastRxBytes = 0;

    if (!request || requestBytes < Ath10k::kHTCHeaderBytes || requestBytes > Ath10k::kHTCControlMaxBytes || (expectResponse && (!response || responseCapacity == 0 || responseCapacity > Ath10k::kHTCControlMaxBytes)) || !_runtimeActive || !_runtimeCE1Armed || !_cePipesProgrammed || !_boot.readyValidated || !_htcReadyBuffer.allocated() || !_ceSrcRings[txCE].allocated() || !_ceDstRings[rxCE].allocated() || txEntries == 0 || rxEntries == 0 || _dmaQuarantine || _htcControlExchangeUncertain)
        return false;

    _htcStatus = "control-buffer-allocation-failed";
    if (!_htcControlBuffer.allocated() && !_htcControlBuffer.allocate(Ath10k::kHTCControlMaxBytes, Ath10k::kCEDescriptorRingAlign, _dmaMapper))
        return false;

    _htcStatus = "control-ring-state-invalid";
    Ath10k::CESnapshot txBefore {};
    Ath10k::CESnapshot rxBefore {};
    if (!Ath10k::readCESnapshot(_regs, txCE, txBefore) || !Ath10k::readCESnapshot(_regs, rxCE, rxBefore) || !validateBMIPipeStructure(txCE, txBefore) || !validateBMIPipeStructure(rxCE, rxBefore) || txBefore.srcWriteIndex >= txEntries || txBefore.currentSrcRead >= txEntries || txBefore.srcWriteIndex != txBefore.currentSrcRead || rxBefore.dstWriteIndex >= rxEntries || rxBefore.currentDstRead >= rxEntries || rxBefore.dstWriteIndex != _runtimeRxNext || _runtimeRxSlot >= rxEntries)
        return false;

    auto *txRing = reinterpret_cast<Ath10k::CEDescriptor32 *>(
        _ceSrcRings[txCE].virtualAddress());
    auto *rxRing = reinterpret_cast<Ath10k::CEDescriptor32 *>(
        _ceDstRings[rxCE].virtualAddress());
    if (!_ceDstRings[rxCE].syncFromDevice() || rxRing[_runtimeRxSlot].nbytes != 0 || rxRing[_runtimeRxSlot].address != static_cast<UInt32>(_htcReadyBuffer.dmaAddress()))
        return false;

    _htcStatus = "control-tx-sync-failed";
    bzero(_htcControlBuffer.virtualAddress(),
          static_cast<size_t>(_htcControlBuffer.length()));
    bcopy(request, _htcControlBuffer.virtualAddress(), requestBytes);
    // Endpoint 0 sequence starts at zero; failed submissions require reset.
    reinterpret_cast<UInt8 *>(_htcControlBuffer.virtualAddress())[5] = static_cast<UInt8>(_htcControlTxCount);
    if (!_htcControlBuffer.syncForDevice())
        return false;

    const UInt32 txSlot = txBefore.srcWriteIndex;
    const UInt32 txNext = Ath10k::ceRingNext(txSlot, txEntries);
    auto *txDesc = &txRing[txSlot];
    bzero(txDesc, sizeof(*txDesc));
    txDesc->address = static_cast<UInt32>(_htcControlBuffer.dmaAddress());
    txDesc->nbytes = static_cast<UInt16>(requestBytes);
    txDesc->flags = 0; // HTC transfer_id is endpoint 0, not BMI anonymous metadata.
    OSSynchronizeIO();
    if (!_ceSrcRings[txCE].syncForDevice())
        return false;

    _htcControlLastTxSlot = txSlot;
    _htcControlLastTxNext = txNext;
    _htcControlLastTxBytes = requestBytes;
    _htcControlLastRxSlot = _runtimeRxSlot;
    _htcControlLastRxNext = _runtimeRxNext;
    _htcControlExchangeUncertain = true;

    const UInt32 txBase = Ath10k::ceBaseAddress(txCE);
    const UInt32 rxBase = Ath10k::ceBaseAddress(rxCE);
    UInt32 txWrite = 0xffffffffu;
    if (!_regs.write32(txBase + Ath10k::kCESrcWriteIndex, txNext) || !_regs.read32(txBase + Ath10k::kCESrcWriteIndex, txWrite) || txWrite != txNext) {
        _htcStatus = "control-submit-failed";
        return false;
    }

    UInt32 waitedMs = 0;
    UInt32 srcRead = 0xffffffffu;
    UInt32 dstRead = 0xffffffffu;
    UInt16 completedBytes = 0;
    bool txDone = false;
    bool rxDone = false;
    for (;;) {
        _htcControlLastWaitMs = waitedMs;
        OSSynchronizeIO();
        if (!_regs.read32(txBase + Ath10k::kCECurrentSrcRead, srcRead) || !_regs.read32(rxBase + Ath10k::kCECurrentDstRead, dstRead) || srcRead >= txEntries || dstRead >= rxEntries || !_regs.read32(Ath10k::kQca6174RegisterLayout.fwIndicatorAddress, _boot.fwIndicator) || _boot.fwIndicator == 0xffffffffu) {
            _htcStatus = "control-poll-failed";
            return false;
        }
        _runtimeLastCE1Read = dstRead;
        if (_boot.fwIndicator & Ath10k::kFwIndicatorEventPending) {
            _boot.firmwareCrash = true;
            _htcStatus = "firmware-crash-indicated";
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: HTC firmware crash waited=%u ms CE0 src=%u/%u CE1 dst=%u/%u indicator=0x%x\n",
                              waitedMs, srcRead, txNext, dstRead, _runtimeRxNext, _boot.fwIndicator);
            return false;
        }
        if (!_ceDstRings[rxCE].syncFromDevice()) {
            _htcStatus = "control-rx-sync-failed";
            return false;
        }

        txDone = srcRead == txNext;
        completedBytes = rxRing[_runtimeRxSlot].nbytes;
        rxDone = completedBytes != 0;
        _htcControlLastRxBytes = completedBytes;
        if (txDone && (expectResponse ? rxDone : !rxDone))
            break;
        if (waitedMs >= Ath10k::kHTCServiceTimeoutMs)
            break;
        IOSleep(Ath10k::kHTCServicePollMs);
        ++waitedMs;
    }

    _htcControlLastWaitMs = waitedMs;
    _runtimeLastCE1Read = dstRead;
    _runtimeLastRxBytes = completedBytes;
    if (!txDone || (expectResponse && !rxDone) || (!expectResponse && rxDone)) {
        _htcStatus = !txDone ? "control-tx-timeout" : (expectResponse ? "control-response-timeout" : "unexpected-control-response");
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: HTC control TIMEOUT/UNEXPECTED response=%s waited=%u ms tx=%s rx-bytes=%u CE0 src=%u/%u CE1 dst=%u/%u\n",
                          expectResponse ? "required" : "forbidden", waitedMs,
                          txDone ? "done" : "pending", completedBytes, srcRead, txNext,
                          dstRead, _runtimeRxNext);
        return false;
    }

    // The source descriptor is complete and can be reused. Keep the receive
    // descriptor owned until the response has been copied and reposted.
    txDesc->nbytes = 0;
    txDesc->flags = 0;
    OSSynchronizeIO();
    if (!_ceSrcRings[txCE].syncForDevice()) {
        _htcStatus = "control-tx-cleanup-failed";
        return false;
    }

    if (expectResponse) {
        if (completedBytes > responseCapacity || completedBytes > _htcReadyBuffer.length() || !_htcReadyBuffer.syncFromDevice()) {
            _htcStatus = "control-response-size-or-sync-failed";
            return false;
        }
        // Capture the synchronized packet before validation or RX repost clears it.
        // One bounded log line includes the entire observed 20-byte response.
        const auto *raw = reinterpret_cast<const UInt8 *>(_htcReadyBuffer.virtualAddress());
        const UInt32 prefixBytes = completedBytes < 32 ? completedBytes : 32;
        const char hex[] = "0123456789abcdef";
        char prefix[65] {};
        for (UInt32 i = 0; i < prefixBytes; ++i) {
            prefix[2 * i] = hex[raw[i] >> 4];
            prefix[2 * i + 1] = hex[raw[i] & 15];
        }
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: HTC CONTROL RX bytes=%u payload=%u flags=0x%02x trailer-field=%u prefix=%s\n",
                          completedBytes, completedBytes >= 4 ? Ath10k::htcReadLE16(raw + 2) : 0,
                          completedBytes >= 2 ? raw[1] : 0, completedBytes >= 5 ? raw[4] : 0, prefix);
        if (completedBytes < Ath10k::kHTCHeaderBytes + 2 || Ath10k::htcReadLE16(reinterpret_cast<const UInt8 *>(_htcReadyBuffer.virtualAddress()) + Ath10k::kHTCHeaderBytes) != expectedMessageId) {
            _htcStatus = "unexpected-control-response-id";
            return false;
        }
        bcopy(_htcReadyBuffer.virtualAddress(), response, completedBytes);
        responseBytes = completedBytes;
        ++_runtimeRxCompletedCount;
        ++_htcControlRxCount;
        _htcControlLastRxBytes = completedBytes;

        if (!htcRepostRuntimeReceive()) {
            _htcStatus = "control-rx-repost-failed";
            return false;
        }
        _htcControlExchangeUncertain = false;
    } else {
        _htcControlExchangeUncertain = false;
    }

    ++_htcControlTxCount;
    _htcStatus = expectResponse ? "control-exchange-complete" : "control-submit-complete";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: HTC control %s tx=%u bytes=%u waited=%u ms CE0 src=%u->%u\n",
                      expectResponse ? "EXCHANGE COMPLETE" : "SUBMIT COMPLETE",
                      _htcControlTxCount, requestBytes, waitedMs, txSlot, txNext);
    return true;
}

bool Ath10kPCIDevice::runHTCServiceSetup()
{
    // Never erase ownership uncertainty or repeat service assignment without reset.
    if (_htcAttempted || _htcControlExchangeUncertain)
        return false;
    _htcAttempted = true;
    _htcSetupCompleteSent = false;
    _htcReservedControlConnected = false;
    _htcServiceSetupSucceeded = false;
    _htcControlExchangeUncertain = false;
    _htcCreditFlowDeferred = true;
    _htcControlTxCount = 0;
    _htcControlRxCount = 0;
    _htcControlLastTxBytes = 0;
    _htcControlLastRxBytes = 0;
    _htcControlLastTxSlot = 0xffffffffu;
    _htcControlLastTxNext = 0xffffffffu;
    _htcControlLastRxSlot = 0xffffffffu;
    _htcControlLastRxNext = 0xffffffffu;
    _htcControlLastWaitMs = 0;
    _htcStatus = "service-prerequisite-mismatch";
    _htcReservedControl = Ath10k::HTCServiceInfo {};
    _htcWMIControl = Ath10k::HTCServiceInfo {};
    _htcHTTData = Ath10k::HTCServiceInfo {};

    if (!_runtimeActive || !_runtimeCE1Armed || !_boot.readyValidated || !_boot.ready.maxEndpoints || !_boot.ready.credits || _boot.ready.credits > 255 || !_cePipesProgrammed || !_htcReadyBuffer.allocated() || _dmaQuarantine)
        return false;
    if (!_htcControlBuffer.allocated() && !_htcControlBuffer.allocate(Ath10k::kHTCControlMaxBytes, Ath10k::kCEDescriptorRingAlign, _dmaMapper)) {
        _htcStatus = "control-buffer-allocation-failed";
        return false;
    }

    UInt8 reservedUplink = 0xff;
    UInt8 reservedDownlink = 0xff;
    if (!Ath10k::mapQCA6174ServiceToPipes(Ath10k::kSvcRsvdCtrl,
                                          reservedUplink, reservedDownlink)) {
        _htcStatus = "reserved-control-map-failed";
        return false;
    }
    _htcReservedControl.serviceId = Ath10k::kSvcRsvdCtrl;
    _htcReservedControl.endpoint = 0;
    _htcReservedControl.maxMessageSize = Ath10k::kHTCControlMaxBytes;
    _htcReservedControl.uplinkPipe = reservedUplink;
    _htcReservedControl.downlinkPipe = reservedDownlink;
    _htcReservedControl.status = Ath10k::kHTCServiceStatusSuccess;
    _htcReservedControl.connected = true;
    _htcReservedControl.creditFlowEnabled = false;
    _htcReservedControlConnected = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: HTC reserved-control LOCAL endpoint=0 uplink=CE%u downlink=CE%u max=%u\n",
                      reservedUplink, reservedDownlink, _htcReservedControl.maxMessageSize);

    UInt8 frame[Ath10k::kHTCControlMaxBytes] {};
    UInt8 response[Ath10k::kHTCControlMaxBytes] {};
    UInt32 responseBytes = sizeof(response);
    const UInt16 deferredFlags = Ath10k::kHTCConnFlagDisableCreditFlow;
    _htcStatus = "htt-data-build-failed";
    const UInt16 httService = static_cast<UInt16>(Ath10k::kSvcHTTData);
    const UInt32 httRequestBytes = Ath10k::buildHTCConnectServiceFrame(
        frame, sizeof(frame), httService, deferredFlags);
    if (!httRequestBytes || !htcSubmitControlFrame(frame, httRequestBytes, true, Ath10k::kHTCMessageConnectServiceResponse, response, responseBytes)) {
        return false;
    }
    const char *httError = Ath10k::parseHTCConnectServiceResponse(
        response, responseBytes, httService, _boot.ready.maxEndpoints,
        _htcHTTData);
    if (httError) {
        _htcStatus = httError;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: HTC SERVICE HTT_DATA INVALID reason=%s status=%u endpoint=%u max=%u\n",
                          httError, _htcHTTData.status, _htcHTTData.endpoint,
                          _htcHTTData.maxMessageSize);
        return false;
    }
    if (!Ath10k::mapQCA6174ServiceToPipes(Ath10k::kSvcHTTData,
                                          _htcHTTData.uplinkPipe,
                                          _htcHTTData.downlinkPipe)) {
        _htcStatus = "htt-data-map-failed";
        return false;
    }
    _htcHTTData.creditFlowEnabled = false;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: HTC SERVICE HTT_DATA READY endpoint=%u max=%u uplink=CE%u downlink=CE%u\n",
                      _htcHTTData.endpoint, _htcHTTData.maxMessageSize,
                      _htcHTTData.uplinkPipe, _htcHTTData.downlinkPipe);

    responseBytes = sizeof(response);
    _htcStatus = "wmi-control-build-failed";
    const UInt16 wmiService = static_cast<UInt16>(Ath10k::kSvcWMIControl);
    const UInt32 wmiRequestBytes = Ath10k::buildHTCConnectServiceFrame(
        frame, sizeof(frame), wmiService, static_cast<UInt16>(_boot.ready.credits << 8));
    if (!wmiRequestBytes || !htcSubmitControlFrame(frame, wmiRequestBytes, true, Ath10k::kHTCMessageConnectServiceResponse, response, responseBytes)) {
        return false;
    }
    const char *wmiError = Ath10k::parseHTCConnectServiceResponse(
        response, responseBytes, wmiService, _boot.ready.maxEndpoints,
        _htcWMIControl);
    if (wmiError) {
        _htcStatus = wmiError;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: HTC SERVICE WMI_CONTROL INVALID reason=%s status=%u endpoint=%u max=%u\n",
                          wmiError, _htcWMIControl.status, _htcWMIControl.endpoint,
                          _htcWMIControl.maxMessageSize);
        return false;
    }
    if (!Ath10k::mapQCA6174ServiceToPipes(Ath10k::kSvcWMIControl,
                                          _htcWMIControl.uplinkPipe,
                                          _htcWMIControl.downlinkPipe)) {
        _htcStatus = "wmi-control-map-failed";
        return false;
    }
    _htcWMIControl.creditFlowEnabled = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: HTC SERVICE WMI_CONTROL READY endpoint=%u max=%u uplink=CE%u downlink=CE%u credit-flow=negotiated-data-tx-deferred\n",
                      _htcWMIControl.endpoint, _htcWMIControl.maxMessageSize,
                      _htcWMIControl.uplinkPipe, _htcWMIControl.downlinkPipe);

    if (_htcWMIControl.endpoint == _htcHTTData.endpoint) {
        _htcStatus = "duplicate-service-endpoint";
        return false;
    }
    // SETUP_COMPLETE enables WMI SERVICE_READY. CE2 receive and event handling
    // must exist before starting it; this milestone only assigns endpoints.
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: HTC services connected; SETUP_COMPLETE awaits CE2 arm\n");
    _htcServiceSetupSucceeded = true;
    _htcStatus = "services-connected-setup-deferred";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: Phase 3 step 2 HTC SERVICES READY reserved=endpoint0 WMI=endpoint%u HTT=endpoint%u tx=%u rx=%u setup-complete=deferred\n",
                      _htcWMIControl.endpoint, _htcHTTData.endpoint,
                      _htcControlTxCount, _htcControlRxCount);
    return true;
}

bool Ath10kPCIDevice::runWMIBootstrap()
{
    if (_wmi.attempted || _wmi.rxOwned)
        return false;
    _wmi.attempted = true;
    _wmi.status = "wmi-prerequisite-mismatch";
    if (!_runtimeActive || !_htcServiceSetupSucceeded || !_htcWMIControl.connected || !_htcWMIControl.creditFlowEnabled || _htcSetupCompleteSent || _dmaQuarantine)
        return false;
    _wmi.creditsInitialized = _wmi.credits.initialize(
        _boot.ready.credits, _boot.ready.creditSize, _htcWMIControl.endpoint);
    if (!_wmi.creditsInitialized)
        return false;

    // Bounded bootstrap: a single CE2 descriptor, polled with interrupts masked.
    // Handle AVAILABLE before READY, then reset; no unserviced live WMI runtime.
    const UInt32 ce = 2, entries = Ath10k::kCEHostConfig[ce].dstEntries;
    const UInt32 base = Ath10k::ceBaseAddress(ce);
    _wmi.status = "wmi-rx-allocation-failed";
    if (!_wmiRxBuffer.allocated() && !_wmiRxBuffer.allocate(Ath10k::kWMIRxBytes, Ath10k::kCEDescriptorRingAlign, _dmaMapper))
        return false;
    _wmi.status = "wmi-ce2-state-invalid";
    Ath10k::CESnapshot snap {};
    if (!entries || !Ath10k::readCESnapshot(_regs, ce, snap) || !validateBMIPipeStructure(ce, snap) || snap.dstWriteIndex >= entries || snap.currentDstRead >= entries || snap.dstWriteIndex != snap.currentDstRead || !_regs.write32(base + Ath10k::kCEHostIE, 0) || !_regs.write32(base + Ath10k::kCEMiscIE, 0))
        return false;
    UInt32 mask = 0xffffffffu;
    if (!_regs.read32(base + Ath10k::kCEHostIE, mask) || mask != 0 || !_regs.read32(base + Ath10k::kCEMiscIE, mask) || mask != 0)
        return false;
    _wmi.slot = snap.dstWriteIndex;
    _wmi.next = Ath10k::ceRingNext(_wmi.slot, entries);
    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[ce].virtualAddress());
    _wmi.status = "wmi-rx-sync-failed";
    if (!_ceDstRings[ce].syncFromDevice())
        return false;
    auto *desc = &ring[_wmi.slot];
    bzero(desc, sizeof(*desc));
    desc->address = static_cast<UInt32>(_wmiRxBuffer.dmaAddress());
    bzero(_wmiRxBuffer.virtualAddress(), static_cast<size_t>(_wmiRxBuffer.length()));
    OSSynchronizeIO();
    if (!_wmiRxBuffer.syncForDevice() || !_ceDstRings[ce].syncForDevice())
        return false;
    _wmi.rxOwned = true; // Doorbell may take effect even if its readback fails.
    _wmi.status = "wmi-rx-doorbell-failed";
    UInt32 writeback = 0xffffffffu;
    if (!_regs.write32(base + Ath10k::kCEDstWriteIndex, _wmi.next) || !_regs.read32(base + Ath10k::kCEDstWriteIndex, writeback) || writeback != _wmi.next)
        return false;
    _wmi.rxPosted = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: WMI CE2 RX ARMED slot=%u next=%u bytes=%u credits=%u size=%u\n",
                      _wmi.slot, _wmi.next, Ath10k::kWMIRxBytes, _wmi.credits.available, _wmi.credits.size);

    UInt8 setup[Ath10k::kHTCSetupCompleteExFrameBytes] {};
    const UInt32 length = Ath10k::buildHTCSetupCompleteExFrame(setup, sizeof(setup), 0);
    UInt32 unused = 0;
    if (!htcSubmitControlFrame(setup, length, false, 0, nullptr, unused)) {
        _wmi.status = _htcStatus;
        return false;
    }
    _htcSetupCompleteSent = true; // CE consumed, not yet firmware service-ready.
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: HTC SETUP_COMPLETE_EX consumed; waiting for WMI SERVICE_READY\n");
    for (_wmi.waitMs = 0;; ++_wmi.waitMs) {
        _wmi.status = "wmi-poll-failed";
        UInt32 read = 0xffffffffu;
        if (!_regs.read32(base + Ath10k::kCECurrentDstRead, read) || read >= entries || !_regs.read32(Ath10k::kQca6174RegisterLayout.fwIndicatorAddress, _boot.fwIndicator) || _boot.fwIndicator == 0xffffffffu)
            return false;
        if (_boot.fwIndicator & Ath10k::kFwIndicatorEventPending) {
            _boot.firmwareCrash = true;
            _wmi.status = "wmi-firmware-crash-indicated";
            ATH10K_LOG_ERROR("wmi", "firmware-crash stage=bootstrap indicator=0x%08x waited-ms=%u rx=%u credits=%u",
                             _boot.fwIndicator, _wmi.waitMs, _wmi.rxBytes, _wmi.credits.available);
            return false;
        }
        OSSynchronizeIO();
        _wmi.status = "wmi-rx-sync-failed";
        if (!_ceDstRings[ce].syncFromDevice())
            return false;
        _wmi.rxBytes = desc->nbytes;
        if (_wmi.rxBytes) {
            _wmi.status = "wmi-rx-descriptor-invalid";
            if (_wmi.rxBytes > _wmiRxBuffer.length() || desc->address != static_cast<UInt32>(_wmiRxBuffer.dmaAddress()) || !_wmiRxBuffer.syncFromDevice())
                return false;
            const auto *data = reinterpret_cast<const UInt8 *>(_wmiRxBuffer.virtualAddress());
            char prefix[65] {};
            const char hex[] = "0123456789abcdef";
            for (UInt32 i = 0; i < _wmi.rxBytes && i < 32; ++i) {
                prefix[2 * i] = hex[data[i] >> 4];
                prefix[2 * i + 1] = hex[data[i] & 15];
            }
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: WMI CE2 RX bytes=%u waited=%u ms prefix=%s\n", _wmi.rxBytes, _wmi.waitMs, prefix);
            const char *error = Ath10k::parseWMIBootstrapEvent(data, _wmi.rxBytes, _htcWMIControl.endpoint, _wmi);
            if (error) {
                _wmi.status = error;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: WMI bootstrap PARSE ERROR reason=%s event=%u reg-tlv-bytes=%u reg-tlv-offset=%u reg-tlv-count=%u rx-bytes=%u\n",
                                  error, _wmi.eventId, _wmi.regCapsBytes, _wmi.regCapsOffset, _wmi.regCapsCount, _wmi.rxBytes);
                return false;
            }
            ++_wmi.rxCount;
            if (_wmi.serviceReady) {
                _wmi.status = "service-ready-before-reset";
                ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: WMI SERVICE_READY VERIFIED event=%u build=0x%x abi=0x%x chains=%u mem-requests=%u reg-tlv-bytes=%u reg-tlv-count=%u; preparing WMI_INIT\n",
                                         _wmi.eventId, _wmi.fwBuild, _wmi.abi0, _wmi.rfChains, _wmi.memoryRequests,
                                         _wmi.regCapsBytes, _wmi.regCapsCount);
                return true;
            }
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI SERVICE_AVAILABLE VERIFIED count=%u bits=%u; awaiting SERVICE_READY\n",
                              _wmi.availableCount, _wmi.availableBits);
            // Bound even an uninterrupted stream of valid AVAILABLE events.
            if (_wmi.availableCount >= 8) {
                _wmi.status = "wmi-event-limit";
                return false;
            }
            if (_wmi.waitMs >= Ath10k::kWMIServiceReadyTimeoutMs) {
                _wmi.status = "wmi-service-ready-timeout";
                ATH10K_LOG_ERROR("wmi", "bootstrap-timeout stage=service-ready waited-ms=%u event=%u available=%u rxCached=%u status=%s",
                                 _wmi.waitMs, _wmi.eventId, _wmi.availableCount, _wmi.rxCount, _wmi.status);
                return false;
            }
            if (!repostWMIBuffer())
                return false;
            desc = &ring[_wmi.slot];
        }
        if (_wmi.waitMs >= Ath10k::kWMIServiceReadyTimeoutMs) {
            _wmi.status = "wmi-service-ready-timeout";
            ATH10K_LOG_ERROR("wmi", "bootstrap-timeout stage=service-ready waited-ms=%u rx=%u available=%u status=%s",
                             _wmi.waitMs, _wmi.rxBytes, _wmi.availableCount, _wmi.status);
            return false;
        }
        IOSleep(1);
    }
}

bool Ath10kPCIDevice::repostWMIBuffer()
{
    const char *priorStatus = _wmi.status;
    const UInt32 ce = 2, entries = Ath10k::kCEHostConfig[ce].dstEntries;
    _wmi.status = "wmi-repost-state-invalid";
    _wmiLive.ce2RepostRetryable = false;
    Ath10k::CESnapshot snap {};
    if (!_wmi.rxOwned || _wmi.slot >= entries || _wmi.next >= entries)
        return false;
    if (!Ath10k::readCESnapshot(_regs, ce, snap) || !validateBMIPipeStructure(ce, snap) || snap.dstWriteIndex != _wmi.next || snap.currentDstRead >= entries) {
        _wmiLive.ce2RepostRetryable = true;
        _wmi.status = priorStatus;
        return false;
    }
    if (!_ceDstRings[ce].syncFromDevice()) {
        _wmiLive.ce2RepostRetryable = true;
        _wmi.status = priorStatus;
        return false;
    }
    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[ce].virtualAddress());
    auto *old = &ring[_wmi.slot];
    if (!old->nbytes || old->address != static_cast<UInt32>(_wmiRxBuffer.dmaAddress())) {
        _wmiLive.ce2RepostRetryable = true;
        _wmi.status = priorStatus;
        return false;
    }
    const UInt32 slot = _wmi.next, next = Ath10k::ceRingNext(slot, entries);
    bzero(old, sizeof(*old));
    auto *desc = &ring[slot];
    bzero(desc, sizeof(*desc));
    desc->address = static_cast<UInt32>(_wmiRxBuffer.dmaAddress());
    bzero(_wmiRxBuffer.virtualAddress(), static_cast<size_t>(_wmiRxBuffer.length()));
    OSSynchronizeIO();
    _wmi.status = "wmi-repost-sync-failed";
    if (!_wmiRxBuffer.syncForDevice() || !_ceDstRings[ce].syncForDevice())
        return false;
    _wmi.slot = slot;
    _wmi.next = next;
    UInt32 back = 0xffffffffu;
    _wmi.status = "wmi-repost-doorbell-failed";
    if (!_regs.write32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEDstWriteIndex, next) || !_regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEDstWriteIndex, back) || back != next)
        return false;
    ++_wmi.repostCount;
    _wmi.status = priorStatus;
    return true;
}

bool Ath10kPCIDevice::runWMIInit()
{
    if (_wmiInit.attempted || _wmiInit.txOwned)
        return false;
    _wmiInit.attempted = true;
    _wmiInit.status = "wmi-init-prerequisite";
    if (!_runtimeActive || !_wmi.serviceReady || !_wmi.rxOwned || !_htcSetupCompleteSent || _dmaQuarantine || !_htcWMIControl.connected || _htcWMIControl.uplinkPipe != 3 || _htcWMIControl.maxMessageSize < Ath10k::kWMIInitFrameBytes - 8)
        return false;
    _wmiInit.status = "wmi-init-allocation-failed";
    if (!_wmiTxBuffer.allocated() && !_wmiTxBuffer.allocate(Ath10k::kWMIScanChannelsFrameBytes, Ath10k::kCEDescriptorRingAlign, _dmaMapper))
        return false;
    _wmiInit.hostMemoryCount = _wmi.hostMemoryCount;
    _wmiInit.frameBytes = Ath10k::kWMIInitFrameBytes + 20 * _wmiInit.hostMemoryCount;
    if (_wmiInit.frameBytes - 8 > _htcWMIControl.maxMessageSize || _wmiInit.hostMemoryCount > Ath10k::kWMIHostMemoryMax)
        return false;
    for (UInt32 i = 0; i < _wmiInit.hostMemoryCount; ++i) {
        const auto &r = _wmi.hostMemory[i];
        const UInt32 size = Ath10k::hostMemoryRequestBytes(r);
        auto &buffer = _wmiHostMemory[i];
        if (!size || (!buffer.allocated() && !buffer.allocate(size, 128, _dmaMapper)) || buffer.length() != size || !Ath10k::dmaSpan32(buffer.dmaAddress(), size)) {
            _wmiInit.status = "wmi-host-memory-allocation";
            return false;
        }
        bzero(buffer.virtualAddress(), size);
        if (!buffer.syncForDevice()) {
            _wmiInit.status = "wmi-host-memory-sync";
            return false;
        }
        auto &chunk = _wmiInit.hostMemory[i];
        chunk.id = r.id;
        chunk.bytes = size;
        chunk.address = static_cast<UInt32>(buffer.dmaAddress());
    }
    const char *error = Ath10k::buildWMIInit(reinterpret_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()),
                                             static_cast<UInt32>(_wmiTxBuffer.length()), _wmi, _htcWMIControl.endpoint, _deviceId == Ath10k::kQCA9377Device ? 1 : 2, _wmiInit.hostMemory, _wmiInit.hostMemoryCount);
    if (error) {
        _wmiInit.status = error;
        return false;
    }
    _wmiInit.requestedChainMask = Ath10k::wmiReadLE32(
        static_cast<const UInt8 *>(_wmiTxBuffer.virtualAddress()) + 76);
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI INIT RF chains=%u requested-tx-mask=0x%x requested-rx-mask=0x%x source=SERVICE_READY\n",
                      _wmi.rfChains, _wmiInit.requestedChainMask, _wmiInit.requestedChainMask);
    const UInt32 ce = 3, entries = Ath10k::kCEHostConfig[ce].srcEntries;
    Ath10k::CESnapshot snap {};
    _wmiInit.status = "wmi-init-ce3-state";
    if (!Ath10k::readCESnapshot(_regs, ce, snap) || !validateBMIPipeStructure(ce, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead != snap.srcWriteIndex)
        return false;
    // Arm response before submitting INIT. Never resend INIT after uncertain DMA.
    if (!repostWMIBuffer()) {
        _wmiInit.status = _wmi.status;
        return false;
    }
    _wmiInit.txSlot = snap.srcWriteIndex;
    _wmiInit.txNext = Ath10k::ceRingNext(_wmiInit.txSlot, entries);
    auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[ce].virtualAddress());
    auto *tx = &ring[_wmiInit.txSlot];
    bzero(tx, sizeof(*tx));
    tx->address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
    tx->nbytes = static_cast<UInt16>(_wmiInit.frameBytes);
    tx->flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2); // QCA6174 metadata shift.
    OSSynchronizeIO();
    _wmiInit.status = "wmi-init-tx-sync";
    if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[ce].syncForDevice())
        return false;
    _wmiInit.status = "wmi-init-no-credits";
    if (!_wmi.credits.reserve(_wmiInit.frameBytes))
        return false;
    _wmiInit.txOwned = true;
    _wmiInit.hostMemoryOwned = _wmiInit.hostMemoryCount != 0; // Firmware may DMA until verified reset/bus-master disable.
    UInt32 back = 0xffffffffu;
    _wmiInit.status = "wmi-init-submit-failed";
    const UInt32 base = Ath10k::ceBaseAddress(ce);
    if (!_regs.write32(base + Ath10k::kCESrcWriteIndex, _wmiInit.txNext) || !_regs.read32(base + Ath10k::kCESrcWriteIndex, back) || back != _wmiInit.txNext)
        return false;
    _wmiInit.submitted = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: WMI INIT SUBMITTED CE3 endpoint=%u bytes=%u credits=%u outstanding=%u\n",
                      _htcWMIControl.endpoint, _wmiInit.frameBytes, _wmi.credits.available, _wmi.credits.outstanding);
    for (_wmiInit.waitMs = 0;; ++_wmiInit.waitMs) {
        _wmiInit.status = "wmi-init-poll-failed";
        UInt32 read = 0xffffffffu;
        if (!_regs.read32(base + Ath10k::kCECurrentSrcRead, read) || read >= entries || !_regs.read32(Ath10k::kQca6174RegisterLayout.fwIndicatorAddress, _boot.fwIndicator) || _boot.fwIndicator == 0xffffffffu)
            return false;
        if (_boot.fwIndicator & Ath10k::kFwIndicatorEventPending) {
            _boot.firmwareCrash = true;
            _wmiInit.status = "wmi-init-firmware-crash";
            ATH10K_LOG_ERROR("wmi", "firmware-crash stage=init indicator=0x%08x waited-ms=%u tx-consumed=%u ready=%u credits=%u",
                             _boot.fwIndicator, _wmiInit.waitMs, _wmiInit.txConsumed, _wmiInit.ready, _wmi.credits.available);
            return false;
        }
        _wmiInit.txConsumed = read == _wmiInit.txNext;
        // Credit reports may arrive separately on CE1 or piggybacked on CE2.
        for (UInt32 rxCE = 1; rxCE <= 2 && !(_wmiInit.ready && _wmiInit.creditReturned && _wmiInit.txConsumed);
             ++rxCE) {
            const UInt32 slot = rxCE == 1 ? _runtimeRxSlot : _wmi.slot;
            auto *rxRing = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[rxCE].virtualAddress());
            if (slot >= Ath10k::kCEHostConfig[rxCE].dstEntries || !_ceDstRings[rxCE].syncFromDevice())
                return false;
            auto *desc = &rxRing[slot];
            const UInt32 bytes = desc->nbytes;
            if (!bytes)
                continue;
            auto &buffer = rxCE == 1 ? _htcReadyBuffer : _wmiRxBuffer;
            _wmiInit.status = "wmi-init-rx-descriptor";
            if (desc->address != static_cast<UInt32>(buffer.dmaAddress()) || bytes > buffer.length() || !buffer.syncFromDevice())
                return false;
            const auto *raw = reinterpret_cast<const UInt8 *>(buffer.virtualAddress());
            const char hex[] = "0123456789abcdef";
            char prefix[129] {};
            for (UInt32 i = 0; i < bytes && i < 64; ++i) {
                prefix[2 * i] = hex[raw[i] >> 4];
                prefix[2 * i + 1] = hex[raw[i] & 15];
            }
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI INIT RX RAW CE%u bytes=%u prefix=%s\n", rxCE, bytes, prefix);
            error = Ath10k::parseWMIInitResponse(reinterpret_cast<const UInt8 *>(buffer.virtualAddress()),
                                                 bytes, _htcWMIControl.endpoint, _wmi.credits, _wmiInit);
            if (error) {
                _wmiInit.status = error;
                return false;
            }
            ++_wmiInit.rxCount;
            if (_wmiInit.lastEventId == 0x1d011)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI DIAG ACCEPTED count=%u payload-total=%u; continuing credit wait\n",
                                  _wmiInit.diagCount, _wmiInit.diagBytes);
            if (_wmiInit.lastEventId == 0x1d019)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI PKGID ACCEPTED count=%u id=0x%08x; continuing credit wait\n",
                                  _wmiInit.pkgIdCount, _wmiInit.pkgId);
            if (_wmiInit.lastEventId == 0x16006)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI DIAG SUPPORTED count=%u entries=%u; continuing INIT\n",
                                  _wmiInit.diagSupportedCount, _wmiInit.diagSupportedEntries);
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI INIT RX CE%u bytes=%u ready=%s credits=%u outstanding=%u\n",
                              rxCE, bytes, _wmiInit.ready ? "yes" : "no", _wmi.credits.available, _wmi.credits.outstanding);
            if (_wmiInit.rxCount > 32) {
                _wmiInit.status = "wmi-init-event-limit";
                return false;
            }
            if (rxCE == 1) {
                if (!htcRepostRuntimeReceive()) {
                    _wmiInit.status = "wmi-init-ce1-repost";
                    return false;
                }
            } else if (!repostWMIBuffer()) {
                _wmiInit.status = _wmi.status;
                return false;
            }
            // The loop condition now hands any pending packet on the other CE
            // to the persistent receiver once READY/TX/credit are complete.
        }
        if (_wmiInit.ready && _wmiInit.creditReturned && _wmiInit.txConsumed) {
            _wmiInit.completed = true;
            _htcCreditFlowDeferred = false;
            _wmiInit.status = "ready-and-credit-returned";
            ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: WMI INIT PASS READY status=0 credit-returned=yes waited=%u ms\n", _wmiInit.waitMs);
            return true;
        }
        if (_wmiInit.waitMs >= 5000) {
            _wmiInit.status = !_wmiInit.txConsumed ? "wmi-init-tx-timeout" : (!_wmiInit.ready ? "wmi-ready-timeout" : "wmi-credit-return-timeout");
            ATH10K_LOG_ERROR("wmi", "init-timeout status=%s waited-ms=%u tx-consumed=%u ready=%u credit-returned=%u credits=%u",
                             _wmiInit.status, _wmiInit.waitMs, _wmiInit.txConsumed, _wmiInit.ready,
                             _wmiInit.creditReturned, _wmi.credits.outstanding);
            return false;
        }
        IOSleep(1);
    }
}

const char *Ath10kPCIDevice::serviceWMIEcho(UInt64 nowMs)
{
    if (_wmiEcho.completed)
        return nullptr;
    if (!_wmiEcho.attempted) {
        _wmiEcho.attempted = true;
        _wmiEcho.startedMs = nowMs;
        _wmiEcho.status = "wmi-echo-prerequisite";
        if (!_wmiLive.active || !_runtimeActive || !_wmiInit.completed || !_wmiInit.txConsumed || !_wmi.rxOwned || !_runtimeCE1Armed || _dmaQuarantine || !_htcWMIControl.connected || _htcWMIControl.uplinkPipe != 3 || _htcWMIControl.maxMessageSize < 12 || _wmi.credits.outstanding || !_wmiTxBuffer.allocated() || !_ceSrcRings[3].allocated())
            return _wmiEcho.status;
        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
        _wmiEcho.status = "wmi-echo-ce3-state";
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead != snap.srcWriteIndex || snap.srcWriteIndex != _wmiInit.txNext || !_ceSrcRings[3].syncFromDevice()) {
            _wmiEcho.attempted = false;
            return _wmiEcho.status;
        }
        // INIT has been consumed and the CE3 ring is idle: its retained DMA
        // buffer can now hold ECHO. The allocation remains retained until reset.
        _wmiEcho.status = "wmi-echo-build";
        if (!Ath10k::buildWMIEcho(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()),
                                  static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, _wmiEcho.cookie))
            return _wmiEcho.status;
        _wmiEcho.txSlot = snap.srcWriteIndex;
        _wmiEcho.txNext = Ath10k::ceRingNext(_wmiEcho.txSlot, entries);
        auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
        auto *desc = &ring[_wmiEcho.txSlot];
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
        desc->nbytes = Ath10k::kWMIEchoFrameBytes;
        desc->flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2);
        OSSynchronizeIO();
        _wmiEcho.status = "wmi-echo-tx-sync";
        if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[3].syncForDevice())
            return _wmiEcho.status;
        _wmiEcho.status = "wmi-echo-no-credit";
        if (!_wmi.credits.reserve(Ath10k::kWMIEchoFrameBytes))
            return _wmiEcho.status;
        // Never refund or retry after an uncertain doorbell.
        _wmiEcho.txOwned = true;
        _wmiEcho.status = "wmi-echo-submit-failed";
        UInt32 back = 0xffffffffu;
        const UInt32 doorbell = Ath10k::ceBaseAddress(3) + Ath10k::kCESrcWriteIndex;
        if (!_regs.write32(doorbell, _wmiEcho.txNext) || !_regs.read32(doorbell, back) || back != _wmiEcho.txNext)
            return _wmiEcho.status;
        _wmiEcho.submitted = true;
        _wmiEcho.status = "waiting-for-echo-and-credit";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: WMI ECHO SUBMITTED CE3 cookie=0x%08x sequence=1 bytes=%u credits=%u outstanding=%u\n",
                          _wmiEcho.cookie, Ath10k::kWMIEchoFrameBytes, _wmi.credits.available, _wmi.credits.outstanding);
    }
    if (!_wmiEcho.submitted)
        return _wmiEcho.status;
    _wmiEcho.elapsedMs = nowMs - _wmiEcho.startedMs;
    UInt32 read = 0xffffffffu;
    if (!_regs.read32(Ath10k::ceBaseAddress(3) + Ath10k::kCECurrentSrcRead, read) || (read != _wmiEcho.txSlot && read != _wmiEcho.txNext)) {
        _wmiEcho.status = "wmi-echo-tx-index";
        return _wmiEcho.status;
    }
    _wmiEcho.txConsumed = read == _wmiEcho.txNext;
    _wmiEcho.creditReturned = _wmi.credits.outstanding == 0;
    if (_wmiEcho.elapsedMs >= 5000) {
        _wmiEcho.status = !_wmiEcho.txConsumed ? "wmi-echo-tx-timeout" : (!_wmiEcho.replyReceived ? "wmi-echo-reply-timeout" : (!_wmiEcho.creditReturned ? "wmi-echo-credit-timeout" : "wmi-echo-deadline"));
        return _wmiEcho.status;
    }
    if (_wmiEcho.txConsumed && _wmiEcho.replyReceived && _wmiEcho.creditReturned) {
        _wmiEcho.completed = true;
        _wmiEcho.status = "reply-and-credit-returned";
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: WMI ECHO PASS cookie=0x%08x tx-consumed=yes reply=yes credit-returned=yes elapsed=%llu ms\n",
                                 _wmiEcho.cookie, static_cast<unsigned long long>(_wmiEcho.elapsedMs));
    }
    return nullptr;
}

bool Ath10kPCIDevice::allocateHTTRxPool()
{
    auto &s = _rxSetup;
    auto fail = [&s](const char *buffer, UInt32 chunk, const Ath10kDMABuffer &failed) {
        s.allocationBuffer = buffer;
        s.allocationChunk = chunk;
        s.allocationFailure = failed.allocationFailure();
        s.allocationStatus = static_cast<UInt32>(failed.allocationFailureStatus());
        s.allocationBytes = failed.allocationFailureRequestedBytes();
        s.allocationPhysical = failed.allocationFailurePhysicalAddress();
    };
    if (!_httRxIndex.allocated() && !_httRxIndex.allocate(8, 8, _dmaMapper)) {
        fail("index", 0xffffffffu, _httRxIndex);
        return false;
    }
    if (!_httRxRing.allocated() && !_httRxRing.allocate(Ath10k::kHTTRingEntries * 4, 8, _dmaMapper)) {
        fail("ring", 0xffffffffu, _httRxRing);
        return false;
    }
    for (UInt32 i = 0; i < Ath10k::kHTTRxChunks; ++i) {
        auto &chunk = _httRxPool[i];
        if (chunk.allocated())
            continue;
        // The card is 32-bit only and this machine has no IOMapper. Keep every
        // mapping in the 64 KiB class that CE rings already prove, and fall
        // back to a physical placement below 4 GiB when the unrestricted
        // allocation cannot be expressed as one contiguous 32-bit span.
        if (!chunk.allocate(Ath10k::kHTTRxChunkBytes, 128, _dmaMapper, Ath10kDMABuffer::Role::Payload) &&
            !chunk.allocate(Ath10k::kHTTRxChunkBytes, 128, _dmaMapper, Ath10kDMABuffer::Role::Payload, 32)) {
            fail("pool", i, chunk);
            return false;
        }
    }
    s.allocationBuffer = "none";
    s.allocationChunk = 0xffffffffu;
    s.allocationFailure = "none";
    s.allocationStatus = 0;
    s.allocationBytes = 0;
    s.allocationPhysical = 0;
    return true;
}

const char *Ath10kPCIDevice::serviceRxSetup(UInt64 nowMs)
{
    auto &s = _rxSetup;
    if (!_wmiLive.active || !_runtimeActive || _dmaQuarantine)
        return "rx-setup-inactive";
    if (s.completed)
        return nullptr;
    if (s.ringOwned && !s.submitted && s.stage == 4)
        return "rx-setup-ring-owned";
    if (!s.attempted) {
        s.attempted = true;
        s.wmiNext = _wmiEcho.txNext;
        if (!_wmiLive.active || !_runtimeActive || !_wmiInit.ready || !_wmiEcho.completed || !_wmiEcho.txConsumed || !_htcHTTData.connected || _htcHTTData.uplinkPipe != 4 || _htcHTTData.downlinkPipe != 1 || _htcHTTData.creditFlowEnabled || _dmaQuarantine)
            return "rx-setup-prerequisite";
        if (!_httTxBuffer.allocate(64, 8, _dmaMapper))
            return "htt-tx-allocation";
        _filterEcho = {};
        _filterEcho.cookie = Ath10k::kHTTSetupCookie;
    }
    if (s.stage >= 6)
        return "rx-setup-stage";
    const UInt32 ce = s.stage < 3 ? 3 : 4;
    auto &buffer = ce == 3 ? _wmiTxBuffer : _httTxBuffer;
    if (!s.submitted) {
        if (s.stage == 4) {
            if (s.allocationRetryMs) {
                if (nowMs < s.allocationRetryMs)
                    return nullptr;
                s.allocationRetryMs = 0;
            }
            // One diagnostic pool, never recycled or rewritten while DMA is live.
            if (!allocateHTTRxPool()) {
                ++s.allocationAttempts;
                s.status = "htt-rx-allocation-retry";
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "Ath10kMac: HTT RX allocation retry %u/%u buffer=%s chunk=%u failure=%s status=0x%x bytes=%llu physical=0x%llx\n",
                                  s.allocationAttempts, Ath10k::kHTTRxAllocationAttempts, s.allocationBuffer, s.allocationChunk,
                                  s.allocationFailure, s.allocationStatus,
                                  static_cast<unsigned long long>(s.allocationBytes),
                                  static_cast<unsigned long long>(s.allocationPhysical));
                if (s.allocationAttempts < Ath10k::kHTTRxAllocationAttempts) {
                    s.allocationRetryMs = nowMs + Ath10k::kHTTRxAllocationRetryMs;
                    return nullptr;
                }
                return "htt-rx-allocation";
            }
            for (const auto &chunk : _httRxPool)
                if (!Ath10k::dmaSpan32(chunk.dmaAddress(), chunk.length()))
                    return "htt-rx-address";
            if (!Ath10k::dmaSpan32(_httRxRing.dmaAddress(), _httRxRing.length()) || !Ath10k::dmaSpan32(_httRxIndex.dmaAddress(), _httRxIndex.length()))
                return "htt-rx-address";
            auto *ring = static_cast<UInt8 *>(_httRxRing.virtualAddress());
            bzero(ring, static_cast<size_t>(_httRxRing.length()));
            for (auto &chunk : _httRxPool) {
                bzero(chunk.virtualAddress(), static_cast<size_t>(chunk.length()));
                if (!chunk.syncForDevice())
                    return "htt-rx-sync";
            }
            // 初次填 ring 时同步重建地址反向索引；refill 换映射时逐条插入。
            Ath10k::rxAddressIndexClear(s);
            for (UInt32 i = 0; i < Ath10k::kHTTRxPosted; ++i) {
                const auto &chunk = _httRxPool[Ath10k::httRxChunkOf(i)];
                const UInt64 address = chunk.dmaAddress() + UInt64(Ath10k::httRxChunkOffset(i)) * Ath10k::kHTTRxBufferBytes;
                s.bufferIds[i] = static_cast<UInt16>(i);
                s.addresses[i] = static_cast<UInt32>(address);
                Ath10k::rxAddressIndexInsert(s, i);
                Ath10k::htcWriteLE32(ring + 4 * i, static_cast<UInt32>(address));
            }
            Ath10k::htcWriteLE32(static_cast<UInt8 *>(_httRxIndex.virtualAddress()), Ath10k::kHTTRxPosted);
            if (!_httRxRing.syncForDevice() || !_httRxIndex.syncForDevice())
                return "htt-rx-sync";
        }
        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[ce].srcEntries;
        if (!_ceSrcRings[ce].allocated() || !Ath10k::readCESnapshot(_regs, ce, snap) || !validateBMIPipeStructure(ce, snap) || snap.srcWriteIndex >= entries || snap.srcWriteIndex != snap.currentSrcRead || (ce == 3 && snap.srcWriteIndex != s.wmiNext) || (ce == 4 && s.stage > 3 && snap.srcWriteIndex != s.httNext) || !_ceSrcRings[ce].syncFromDevice())
            return "rx-setup-ce-state";
        if (ce == 3 && _wmi.credits.outstanding)
            return "rx-setup-credit-outstanding";
        auto *frame = static_cast<UInt8 *>(buffer.virtualAddress());
        const UInt32 bytes = Ath10k::buildRxSetup(frame, static_cast<UInt32>(buffer.length()), s.stage,
                                                  _htcWMIControl.endpoint, _htcHTTData.endpoint, _wmiInit.mac,
                                                  _httRxIndex.dmaAddress(), _httRxRing.dmaAddress());
        if (!Ath10k::dmaSpan32(buffer.dmaAddress(), bytes))
            return "rx-setup-tx-address";
        if (!bytes || (bytes - 8) > (ce == 3 ? _htcWMIControl.maxMessageSize : _htcHTTData.maxMessageSize))
            return "rx-setup-build";
        s.txSlot = snap.srcWriteIndex;
        s.txNext = Ath10k::ceRingNext(s.txSlot, entries);
        auto *desc = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[ce].virtualAddress()) + s.txSlot;
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(buffer.dmaAddress());
        desc->nbytes = static_cast<UInt16>(bytes);
        desc->flags = static_cast<UInt16>(frame[0] << 2);
        OSSynchronizeIO();
        if (!buffer.syncForDevice() || !_ceSrcRings[ce].syncForDevice())
            return "rx-setup-tx-sync";
        if (ce == 3 && !_wmi.credits.reserve(bytes))
            return "rx-setup-no-credit";
        if (s.stage == 2)
            _filterEcho.submitted = true;
        if (s.stage == 3)
            s.versionRequested = true;
        // Ownership precedes the first doorbell attempt, even if MMIO fails.
        s.txOwned = true;
        if (s.stage == 4)
            s.ringOwned = true;
        s.startedMs = nowMs;
        UInt32 back = 0xffffffffu;
        const UInt32 doorbell = Ath10k::ceBaseAddress(ce) + Ath10k::kCESrcWriteIndex;
        s.status = "rx-setup-submit-failed";
        if (!_regs.write32(doorbell, s.txNext) || !_regs.read32(doorbell, back) || back != s.txNext)
            return s.status;
        s.submitted = true;
        s.status = "waiting-for-setup-stage";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: RX SETUP SUBMITTED stage=%u CE%u bytes=%u\n", s.stage, ce, bytes);
    }
    UInt32 read = 0xffffffffu;
    const bool readOK = _regs.read32(Ath10k::ceBaseAddress(ce) + Ath10k::kCECurrentSrcRead, read);
    ++s.txIndexReadAttempts;
    s.txIndexLastCE = ce;
    s.txIndexLastValue = read;
    s.txIndexLastReadSucceeded = readOK;
    const bool indexExpected = readOK && (read == s.txSlot || read == s.txNext);
    if (!indexExpected) {
        if (!readOK)
            ++s.txIndexReadFailures;
        else
            ++s.txIndexUnexpectedReads;
        s.status = "waiting-for-tx-index";
        const UInt64 elapsedMs = nowMs - s.startedMs;
        if (elapsedMs >= 5000) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error,
                              "Ath10kMac: RX SETUP TX INDEX TIMEOUT stage=%u CE%u read-ok=%s read=%u slot=%u next=%u attempts=%u read-failures=%u unexpected=%u elapsed=%llu ms DMA ownership retained until runtime quiesce\n",
                              s.stage, ce, readOK ? "yes" : "no", read, s.txSlot, s.txNext,
                              s.txIndexReadAttempts, s.txIndexReadFailures, s.txIndexUnexpectedReads,
                              static_cast<unsigned long long>(elapsedMs));
            return readOK ? "rx-setup-tx-index-timeout" : "rx-setup-tx-index-read-timeout";
        }
        if (s.txIndexReadAttempts == 1 || (s.txIndexReadAttempts % 1000u) == 0) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn,
                              "Ath10kMac: RX SETUP TX INDEX pending stage=%u CE%u read-ok=%s read=%u slot=%u next=%u attempts=%u elapsed=%llu ms\n",
                              s.stage, ce, readOK ? "yes" : "no", read, s.txSlot, s.txNext,
                              s.txIndexReadAttempts, static_cast<unsigned long long>(elapsedMs));
        }
        // The doorbell may already have transferred descriptor ownership.
        // Do not rewrite/repost it or advance the stage on an uncertain sample.
        return nullptr;
    }
    s.status = "waiting-for-setup-stage";
    const bool consumed = read == s.txNext;
    const bool creditsOK = ce != 3 || !_wmi.credits.outstanding;
    const bool responseOK = (s.stage != 2 || _filterEcho.replyReceived) && (s.stage != 3 || s.versionReceived);
    if (nowMs - s.startedMs >= 5000)
        return !consumed ? "rx-setup-tx-timeout" : (!creditsOK ? "rx-setup-credit-timeout" : "rx-setup-response-timeout");
    if (consumed && creditsOK && responseOK) {
        if (ce == 3)
            s.wmiNext = s.txNext;
        else
            s.httNext = s.txNext;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: RX SETUP STAGE COMPLETE stage=%u CE%u version=%u.%u\n", s.stage, ce, s.major, s.minor);
        ++s.stage;
        s.submitted = false;
        if (s.stage == 6) {
            s.completed = true;
            s.status = "transport-complete-ordered-rx-ready";
        }
    }
    return nullptr;
}

const char *Ath10kPCIDevice::serviceHTTRx()
{
    _rxDefrag.syncPeerIdentityGenerations(_connection);
    auto &s = _rxSetup;
    UInt32 processed = 0;
    bool poolSynced[Ath10k::kHTTRxChunks] {};
    bool waitingForDone = false;
    bool timeExpired = false;
    const UInt64 rxDeadlineNS = _service.deadlineFor(Ath10k::RuntimeServiceClass::RX, Ath10k::uptimeNS());
    if (s.pendingMPDUs > s.pendingHigh)
        s.pendingHigh = s.pendingMPDUs;
    if (s.pendingMPDUs)
        ++s.batchCalls;
    while (s.pendingMPDUs && processed < Ath10k::kHTTRxBudget) {
        // RX 时间片用尽即让出；剩余工作交给 1 ms 续调度，绝不整批独占 WorkLoop。
        if (Ath10k::RuntimeServiceState::expiredAt(rxDeadlineNS, Ath10k::uptimeNS())) {
            timeExpired = true;
            break;
        }
        const char *error = serviceHTTRxOne(poolSynced);
        if (error) {
            // Missing DONE is not proof of completed DMA. Keep ownership and
            // indices unchanged, retry on the next tick, but stop safely if
            // the descriptor never becomes ready. Linux treats this as EIO.
            if (!strcmp(error, "htt-rx-completion-not-ready") || !strcmp(error, "htt-rx-chain-not-ready")) {
                waitingForDone = true;
                break;
            }
            return error;
        }
        s.rxDoneConsecutiveWaits = 0;
        ++processed;
    }
    if (processed > s.batchMax)
        s.batchMax = processed;
    _service.pass.served[Ath10k::runtimeServiceIndex(Ath10k::RuntimeServiceClass::RX)] = processed;
    if (s.pendingMPDUs && (processed == Ath10k::kHTTRxBudget || timeExpired))
        ++s.budgetHits;
    if (timeExpired) {
        _service.truncate(Ath10k::RuntimeServiceClass::RX);
    } else if (s.pendingMPDUs && processed == Ath10k::kHTTRxBudget) {
        _service.pass.remaining[Ath10k::runtimeServiceIndex(Ath10k::RuntimeServiceClass::RX)] = true;
    }
    if (waitingForDone) {
        ++s.rxCompletionWaits;
        if (++s.rxDoneConsecutiveWaits >= Ath10k::kHTTRxDoneRetryLimit) {
            ++s.rxDoneTimeouts;
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: HTT RX DONE timeout mode=%u buffer=%u attention=0x%08x pending=%u read=%u status-read=%u waits=%u recycled=%u\n",
                              s.rxMode, s.rxDoneLastBuffer, s.rxDoneLastAttention, s.pendingMPDUs,
                              s.readIndex, s.statusRead, s.rxDoneConsecutiveWaits, s.recycled);
            return "htt-rx-completion-done-timeout";
        }
    }
    return nullptr;
}

const char *Ath10kPCIDevice::serviceHTTRxOne(bool (&poolSynced)[Ath10k::kHTTRxChunks])
{
    auto &s = _rxSetup;
    if (!s.pendingMPDUs)
        return nullptr;
    if (!_wmiLive.active || !s.ringOwned || _dmaQuarantine)
        return "htt-rx-inactive";
    // One completion; the caller bounds the batch.  A QCA6174 descriptor can
    // announce additional ring2 buffers through frag_info.ring2_more_count
    // (byte 10).  The chained buffers contain payload only, so join them with
    // the first descriptor before decoding and recycle every ownership slot.
    // Bound ownership processing separately from the reusable payload scratch
    // on the IOService. Never place an aggregate-sized array on the kernel
    // stack, even though the ring itself has 1023 posted entries.
    static constexpr UInt32 kServiceBuffers = 256;
    // 5 个 256 元素数组（约 2 KB）挂在 IOService 上：它们在每次调用开头被
    // 整体重置，没有跨调用状态，但留在栈上会吃掉中断/RX worker 的栈预算。
    bzero(&_rxServiceScratch, sizeof(_rxServiceScratch));
    auto &ids = _rxServiceScratch.ids;
    auto &lengths = _rxServiceScratch.lengths;
    auto &peers = _rxServiceScratch.peers;
    auto &peerGenerations = _rxServiceScratch.peerGenerations;
    auto &statuses = _rxServiceScratch.statuses;
    auto &chainCounts = _rxServiceScratch.chainCounts;
    UInt32 count = 0, logical = 0, metadataConsumed = 0;
    bool last = false, splitMPDU = false;
    bzero(_rxServiceData, sizeof(_rxServiceData));
    auto bufferData = [&](UInt16 id) -> const UInt8 * {
        for (UInt32 i = 0; i < count; ++i)
            if (ids[i] == id && _rxServiceData[i])
                return _rxServiceData[i];
        if (_httRecycled[id].allocated()) {
            // The recycled mapping is a distinct IODMACommand/bounce buffer.
            // A previous syncForDevice() only made the buffer visible to the
            // device; it does not invalidate the CPU view after RX DMA.
            if (!_httRecycled[id].syncFromDevice())
                return static_cast<const UInt8 *>(nullptr);
            return static_cast<const UInt8 *>(_httRecycled[id].virtualAddress());
        }
        const UInt32 chunkIndex = Ath10k::httRxChunkOf(id);
        if (!poolSynced[chunkIndex]) {
            if (!_httRxPool[chunkIndex].syncFromDevice())
                return static_cast<const UInt8 *>(nullptr);
            poolSynced[chunkIndex] = true;
        }
        return static_cast<const UInt8 *>(_httRxPool[chunkIndex].virtualAddress()) + UInt64(Ath10k::httRxChunkOffset(id)) * Ath10k::kHTTRxBufferBytes;
    };
    while (logical < kServiceBuffers && !last) {
        const UInt32 firstSlot = (s.readIndex + count) & (Ath10k::kHTTRingEntries - 1);
        const UInt32 metadataSlot = (s.statusRead + metadataConsumed) & (Ath10k::kHTTRingEntries - 1);
        const UInt32 id = s.rxMode == 2 ? s.completionIds[metadataSlot] : s.bufferIds[firstSlot];
        if (id >= Ath10k::kHTTRxPosted)
            return "htt-rx-buffer-id";
        if (s.rxMode == 2 && !s.addressPending[id])
            return "htt-paddr-not-pending";
        const UInt8 *data = bufferData(static_cast<UInt16>(id));
        if (!data)
            return "htt-rx-buffer-sync";
        if (!(Ath10k::wmiReadLE32(data + 4) & 0x80000000u)) {
            ++s.rxCompletionNotDone;
            s.rxDoneLastBuffer = id;
            s.rxDoneLastAttention = Ath10k::wmiReadLE32(data + 4);
            return "htt-rx-completion-not-ready";
        }
        UInt32 chain = data[10];
        // The reusable scratch covers the advertised 3839-byte A-MSDU.
        // Larger chains are still consumed and refilled, but are
        // counted as a recoverable drop instead of stopping the kext.
        const UInt32 availableMeta = s.rxMode == 2 ? s.pendingMPDUs - metadataConsumed : 0;
        if (s.rxMode == 2 && 1u + chain > availableMeta) {
            ++s.rxChainWaits;
            return "htt-rx-chain-not-ready";
        }
        if (count + 1u + chain > kServiceBuffers) {
            // Never clamp a chain: doing so reinterprets payload as a descriptor.
            return "htt-rx-chain-too-many-buffers";
        }
        const UInt32 fragments = 1u + chain;
        statuses[logical] = s.mpduStatus[metadataSlot];
        peers[logical] = s.mpduPeer[metadataSlot];
        peerGenerations[logical] = s.mpduPeerGeneration[metadataSlot];
        lengths[logical] = s.rxMode == 2 ? s.completionLengths[metadataSlot] : 0;
        chainCounts[logical] = static_cast<UInt8>(chain);
        for (UInt32 part = 0; part < fragments; ++part) {
            const UInt32 slot = (s.readIndex + count) & (Ath10k::kHTTRingEntries - 1);
            const UInt32 partMeta = (s.statusRead + metadataConsumed) & (Ath10k::kHTTRingEntries - 1);
            const UInt32 partID = s.rxMode == 2 ? s.completionIds[partMeta] : s.bufferIds[slot];
            if (partID >= Ath10k::kHTTRxPosted)
                return "htt-rx-buffer-id";
            if (s.rxMode == 2 && !s.addressPending[partID])
                return "htt-paddr-not-pending";
            for (UInt32 n = 0; n < count; ++n)
                if (ids[n] == partID)
                    return "htt-rx-duplicate-buffer";
            ids[count] = static_cast<UInt16>(partID);
            _rxServiceData[count] = part ? nullptr : data;
            ++count;
            if (s.rxMode == 2)
                ++metadataConsumed;
        }
        const UInt32 msduFlags = Ath10k::wmiReadLE32(data + 56);
        const bool splitAMSDU = (data[236] & 0x80) && (data[260] & 0x80);
        if (!logical)
            splitMPDU = splitAMSDU || (msduFlags & 0xc000u) == 0x4000u;
        last = (msduFlags & 0x8000u) != 0 || (s.rxMode == 2 && !splitMPDU);
        ++logical;
        if (s.rxMode == 2 && !last && metadataConsumed == s.pendingMPDUs) {
            ++s.rxChainWaits;
            return "htt-rx-chain-not-ready";
        }
    }
    if (!last)
        return "htt-rx-missing-last-msdu";
    // Ordered RX_IND ranges count MPDUs, not MSDUs or payload buffers.
    // Every MSDU through LAST belongs to this single metadata entry.
    if (s.rxMode != 2)
        metadataConsumed = 1;
    // Validate the software completion count before opening a defrag
    // transaction or touching the refill path.
    if (s.rxMode == 2) {
        if (s.pendingMPDUs < metadataConsumed)
            return "htt-paddr-pending-underflow";
    } else if (!s.pendingMPDUs) {
        return "htt-rx-pending-underflow";
    }
    _rxBatch.reset();
    _rxBatch.fragment = s.completionFragment[s.statusRead];
    _rxBatch.transactional = true;
    _rxServiceScratch.firstDescriptorValid = false;
    _rxDefrag.beginTransaction();
    // RX indications are queued before their DMA completions are consumed.
    // If PEER_UNMAP/REMAP was parsed in between, the indication's captured
    // generation is stale even if firmware has already reused the numeric ID.
    // Drop the whole transactional batch before defrag or packet delivery; the
    // DMA buffers are still refilled and ownership is committed below.
    bool stalePeerIdentity = false;
    for (UInt32 n = 0; n < logical; ++n)
        if (peerGenerations[n] != Ath10k::peerIdentityGeneration(_connection, peers[n])) {
            stalePeerIdentity = true;
            Ath10k::rxBatchDrop(_connection, _rxBatch, Ath10k::ConnectionState::Peer);
        }
    if (stalePeerIdentity)
        _rxBatch.failed = true;
    UInt32 assemblyBytesUsed = 0;
    auto abortRXStage = [&]() {
        _rxDefrag.cancelTransaction();
        _rxBatch.wipe();
        if (assemblyBytesUsed)
            AthSecurity::wipe(_rxAssembly, assemblyBytesUsed);
    };
    for (UInt32 n = 0; !stalePeerIdentity && n < logical; ++n) {
        const UInt32 fragments = 1u + chainCounts[n];
        // Scratch lives on the IOService instance, not the kernel stack.
        if (fragments * Ath10k::kHTTRxBufferBytes > sizeof(_rxAssembly)) {
            ++_rxServiceScratch.rxChainDrops;
            _rxBatch.failed = true;
            Ath10k::rxBatchDrop(_connection, _rxBatch, Ath10k::ConnectionState::Length);
            continue;
        }
        UInt32 base = 0;
        for (UInt32 prior = 0; prior < n; ++prior)
            base += 1u + chainCounts[prior];
        const UInt32 available = fragments * Ath10k::kHTTRxBufferBytes;
        const UInt8 *firstPart = _rxServiceData[base];
        const UInt8 *assembled = firstPart;
        if (fragments == 1)
            ++_rxServiceScratch.rxDirect;
        else {
            ++_rxServiceScratch.rxAssembly;
            assembled = _rxAssembly;
            // 每段复制多少字节由 Ath10k::rxAssemblyPartBytes() 决定：第一段整段
            // 复制（描述符/802.11 头），已知长度的后续段按实际用量裁剪。
            for (UInt32 part = 0; part < fragments; ++part) {
                const UInt32 copyBytes = Ath10k::rxAssemblyPartBytes(part, statuses[n], lengths[n], available);
                if (copyBytes) {
                    // 第一段的 CPU 视图在探测循环里已经同步过，直接复用；
                    // 否则会对同一 2 KiB Buffer 重复 syncFromDevice。
                    const UInt8 *data = part ? bufferData(ids[base + part]) : firstPart;
                    if (!data) {
                        abortRXStage();
                        return "htt-rx-buffer-sync";
                    }
                    bcopy(data, _rxAssembly + part * Ath10k::kHTTRxBufferBytes, copyBytes);
#if ATH10K_PERF_COUNTERS
                    ++_perf.rxAssemblyCopyCalls;
                    _perf.rxAssemblyCopyBytes += copyBytes;
#endif
                }
                const UInt32 copied = (part + 1) * Ath10k::kHTTRxBufferBytes;
                if (copied > assemblyBytesUsed)
                    assemblyBytesUsed = copied;
            }
        }
        // Peer, sequence and TID in MPDU start belong to the first MSDU;
        // continuations must not contribute fictitious BA sequences/peers.
        if (!n && statuses[n] == 1) {
            bcopy(assembled, _rxServiceScratch.firstDescriptor,
                  sizeof(_rxServiceScratch.firstDescriptor));
            _rxServiceScratch.firstDescriptorBytes = fragments * Ath10k::kHTTRxBufferBytes;
            _rxServiceScratch.firstDescriptorValid = true;
        }
        // Only PADDR and FRAG synthesize status 8 from FW_RX_DESC_INFO0_DISCARD.
        deliverNetworkRX(assembled, statuses[n], peers[n], lengths[n], available,
                         s.rxMode == 2 || _rxBatch.fragment);
    }
    // Do not publish the staged RX batch yet. Refill allocation, DMA sync,
    // ring writeback and index publication below can still fail; publishing
    // before those operations commit would deliver the same MPDU again when
    // the unchanged completion is retried by the runtime worker.
    // Original contiguous pool stays mapped and is never rewritten. Each buffer
    // migrates to a separate DMA mapping after its first explicit completion.
    // This avoids synchronizing CPU zeros over still-device-owned neighbours
    // when IODMACommand uses a bounce buffer for the original pool.
    for (UInt32 n = 0; n < count; ++n) {
        auto &buffer = _httRecycled[ids[n]];
        if (!buffer.allocated() && !buffer.allocate(Ath10k::kHTTRxBufferBytes, 128, _dmaMapper, Ath10kDMABuffer::Role::Payload)) {
            abortRXStage();
            return "htt-refill-allocation";
        }
        if (!Ath10k::dmaSpan32(buffer.dmaAddress(), Ath10k::kHTTRxBufferBytes)) {
            abortRXStage();
            return "htt-refill-address";
        }
        bzero(buffer.virtualAddress(), Ath10k::kHTTRxBufferBytes);
        if (!buffer.syncForDevice()) {
            abortRXStage();
            return "htt-refill-buffer-sync";
        }
    }
    auto *ring = static_cast<UInt8 *>(_httRxRing.virtualAddress());
    for (UInt32 n = 0; n < count; ++n) {
        UInt32 slot = (s.writeIndex + n) & (Ath10k::kHTTRingEntries - 1);
        Ath10k::htcWriteLE32(ring + 4 * slot, static_cast<UInt32>(_httRecycled[ids[n]].dmaAddress()));
        s.bufferIds[slot] = ids[n];
    }
    if (!_httRxRing.syncForDevice()) {
        abortRXStage();
        return "htt-refill-ring-sync";
    }
    OSSynchronizeIO();
    const UInt32 next = (s.writeIndex + count) & (Ath10k::kHTTRingEntries - 1);
    Ath10k::htcWriteLE32(static_cast<UInt8 *>(_httRxIndex.virtualAddress()), next);
    if (!_httRxIndex.syncForDevice()) {
        abortRXStage();
        return "htt-refill-index-sync";
    }
    s.writeIndex = next;
    s.readIndex = (s.readIndex + count) & (Ath10k::kHTTRingEntries - 1);
    s.statusRead = (s.statusRead + metadataConsumed) & (Ath10k::kHTTRingEntries - 1);
    for (UInt32 n = 0; n < count; ++n) {
        s.addresses[ids[n]] = static_cast<UInt32>(_httRecycled[ids[n]].dmaAddress());
        // 地址已迁移到独立映射：反向索引必须同步，否则合法 RX 会被判成未知地址。
        Ath10k::rxAddressIndexInsert(s, ids[n]);
        s.addressPending[ids[n]] = false;
    }
    s.recycled += count;
    if (s.rxMode == 2)
        s.pendingMPDUs -= metadataConsumed;
    else
        --s.pendingMPDUs;
    // The completion is now committed: all refill DMA operations succeeded,
    // the ring/index were published, and software ownership has advanced.
    // Defrag state/counters follow the same commit boundary as RX ownership.
    _rxDefrag.commitTransaction(_connection);
    _rxBatch.commitDiagnostics(_connection);
    _perf.rxDirect += _rxServiceScratch.rxDirect;
    _perf.rxAssembly += _rxServiceScratch.rxAssembly;
    _connection.rxChainDrops += _rxServiceScratch.rxChainDrops;
    if (_rxServiceScratch.decodeFailures) {
        auto &sample = _rxDecodeSample;
        sample.failures += _rxServiceScratch.decodeFailures;
        if (!sample.valid || (sample.failures & 0xffu) == 0) {
            sample.valid = true;
            setProperty("Ath10kDataRxDecodeFailures", sample.failures, 32);
            setProperty("Ath10kDataRxLastAttention", _rxServiceScratch.lastAttention, 32);
            setProperty("Ath10kDataRxLastDecap", _rxServiceScratch.lastDecap, 32);
            setProperty("Ath10kDataRxLastDescriptorLength", _rxServiceScratch.lastDescriptorLength, 32);
            setProperty("Ath10kDataRxLastIndicatedLength", _rxServiceScratch.lastIndicatedLength, 32);
            setProperty("Ath10kDataRxLastPeer", _rxServiceScratch.lastPeer, 32);
            setProperty("Ath10kDataRxLastStatus", _rxServiceScratch.lastStatus, 32);
        }
    }
    // Commit per-MPDU telemetry and network delivery only once ownership moves.
    if (_rxServiceScratch.firstDescriptorValid) {
        Ath10k::recordRxBlockAck(_connection, _rxServiceScratch.firstDescriptor);
        Ath10k::recordRXRate(_perf.rate, _rxServiceScratch.firstDescriptor,
                             _rxServiceScratch.firstDescriptorBytes);
    }
    for (UInt32 n = 0; n < logical; ++n)
        _connection.rxChainedBuffers += chainCounts[n];
    // Only now may reorder/network delivery make the staged frames visible.
    finishNetworkRX();
    _rxBatch.wipe();
    if (assemblyBytesUsed)
        AthSecurity::wipe(_rxAssembly, assemblyBytesUsed);
    if (_connection.stage != Ath10k::LinkStage::Connected)
        ++s.discardedMPDUs;
    return nullptr;
}

const char *Ath10kPCIDevice::sampleHTTRxPool()
{
    if (!_rxSetup.ringOwned)
        return nullptr;
    for (auto &chunk : _httRxPool) {
        if (!chunk.allocated() || !chunk.syncFromDevice())
            return "htt-pool-read-sync";
    }
    UInt32 done = 0;
    _rxSetup.rxDoneFirstBuffer = 0xffffffffu;
    _rxSetup.rxDoneFirstAttention = 0;
    _rxSetup.rxDoneFirstInfo = 0;
    _rxSetup.rxDoneLastInfo = 0;
    for (UInt32 i = 0; i < Ath10k::kHTTRxPosted; ++i) {
        const auto &chunk = _httRxPool[Ath10k::httRxChunkOf(i)];
        const UInt8 *data = static_cast<const UInt8 *>(chunk.virtualAddress()) + UInt64(Ath10k::httRxChunkOffset(i)) * Ath10k::kHTTRxBufferBytes;
        if (_httRecycled[i].allocated()) {
            if (!_httRecycled[i].syncFromDevice())
                return "htt-pool-buffer-sync";
            data = static_cast<const UInt8 *>(_httRecycled[i].virtualAddress());
        }
        const UInt32 attention = Ath10k::wmiReadLE32(data + 4);
        if (attention & 0x80000000u) {
            const UInt32 info = Ath10k::wmiReadLE32(data + 12);
            if (!done) {
                _rxSetup.rxDoneFirstBuffer = i;
                _rxSetup.rxDoneFirstAttention = attention;
                _rxSetup.rxDoneFirstInfo = info;
            }
            _rxSetup.rxDoneScanLastBuffer = i;
            _rxSetup.rxDoneScanLastAttention = attention;
            _rxSetup.rxDoneLastInfo = info;
            ++done;
        }
    }
    _rxSetup.rxDone = done;
    _rxSetup.ringHostWriteIndex = Ath10k::wmiReadLE32(static_cast<const UInt8 *>(_httRxIndex.virtualAddress()));
    const auto *ringBytes = static_cast<const UInt8 *>(_httRxRing.virtualAddress());
    _rxSetup.ringFirstAddress = Ath10k::wmiReadLE32(ringBytes);
    _rxSetup.ringLastAddress = Ath10k::wmiReadLE32(ringBytes + 4 * (Ath10k::kHTTRxPosted - 1));
    // MSDU_DONE without RX_IND never authorizes reuse. Detect total exhaustion
    // when there is no outstanding completion to process.
    return done == Ath10k::kHTTRxPosted && !_rxSetup.pendingMPDUs ? "htt-diagnostic-pool-exhausted" : nullptr;
}

const char *Ath10kPCIDevice::serviceWMIVdevCreate(UInt64 nowMs)
{
    auto &state = _wmiVdevCreate;
    if (state.completed)
        return nullptr;
    if (!state.attempted) {
        state.attempted = true;
        state.startedMs = nowMs;
        state.status = "vdev-create-prerequisite";
        if (!_wmiLive.active || !_runtimeActive || !_rxSetup.completed || !_wmiEcho.completed || !_wmiEcho.txConsumed || !_wmiInit.ready || !_wmi.rxOwned || !_runtimeCE1Armed || _dmaQuarantine || !_htcWMIControl.connected || _htcWMIControl.uplinkPipe != 3 || _htcWMIControl.maxMessageSize < 28 || _wmi.credits.outstanding || !_wmiTxBuffer.allocated() || !_ceSrcRings[3].allocated())
            return state.status;
        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
        state.status = "vdev-create-ce3-state";
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead != snap.srcWriteIndex || snap.srcWriteIndex != _rxSetup.wmiNext || !_ceSrcRings[3].syncFromDevice()) {
            state.attempted = false;
            return state.status;
        }
        state.status = "vdev-create-build";
        if (!Ath10k::buildWMIVdevCreate(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()),
                                        static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, _wmiInit.mac))
            return state.status;
        state.txSlot = snap.srcWriteIndex;
        state.txNext = Ath10k::ceRingNext(state.txSlot, entries);
        auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
        auto *desc = &ring[state.txSlot];
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
        desc->nbytes = Ath10k::kWMIVdevCreateFrameBytes;
        desc->flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2);
        OSSynchronizeIO();
        state.status = "vdev-create-tx-sync";
        if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[3].syncForDevice())
            return state.status;
        state.status = "vdev-create-no-credit";
        if (!_wmi.credits.reserve(Ath10k::kWMIVdevCreateFrameBytes))
            return state.status;
        state.txOwned = true;
        state.status = "vdev-create-submit-failed";
        UInt32 back = 0xffffffffu;
        const UInt32 doorbell = Ath10k::ceBaseAddress(3) + Ath10k::kCESrcWriteIndex;
        if (!_regs.write32(doorbell, state.txNext) || !_regs.read32(doorbell, back) || back != state.txNext)
            return state.status;
        state.submitted = true;
        state.status = "waiting-for-tx-and-credit";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI VDEV_CREATE SUBMITTED id=0 type=STA sequence=5 bytes=36 credits=%u outstanding=%u\n",
                          _wmi.credits.available, _wmi.credits.outstanding);
    }
    if (!state.submitted)
        return state.status; // No retry after any failed attempt.
    state.elapsedMs = nowMs - state.startedMs;
    UInt32 read = 0xffffffffu;
    if (!_regs.read32(Ath10k::ceBaseAddress(3) + Ath10k::kCECurrentSrcRead, read) || (read != state.txSlot && read != state.txNext)) {
        state.status = "vdev-create-tx-index";
        return state.status;
    }
    state.txConsumed = read == state.txNext;
    state.creditReturned = _wmi.credits.outstanding == 0;
    if (state.elapsedMs >= 5000) {
        state.status = !state.txConsumed ? "vdev-create-tx-timeout" : (!state.creditReturned ? "vdev-create-credit-timeout" : "vdev-create-deadline");
        return state.status;
    }
    if (state.txConsumed && state.creditReturned) {
        state.completed = true;
        state.status = "transport-complete-no-create-response";
        // VDEV_CREATE has no semantic success response in this ath10k TLV path.
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI VDEV_CREATE TRANSPORT PASS id=0 tx-consumed=yes credit-returned=yes elapsed=%llu ms; semantic creation not confirmed\n",
                          static_cast<unsigned long long>(state.elapsedMs));
    }
    return nullptr;
}

const char *Ath10kPCIDevice::serviceWMIRadio(UInt64 nowMs, UInt32 index)
{
    if (index > 4)
        return "radio-index";
    auto &state = _wmiRadio[index];
    const bool previousDone = index ? _wmiRadio[index - 1].completed : _wmiVdevCreate.completed;
    const bool previousConsumed = index ? _wmiRadio[index - 1].txConsumed : _wmiVdevCreate.txConsumed;
    const UInt32 previousNext = index ? _wmiRadio[index - 1].txNext : _wmiVdevCreate.txNext;
    if (state.completed)
        return nullptr;
    if (!state.attempted) {
        if (index == 2) {
            if (!_wmi.regCapsPresent)
                return "regulatory-capabilities-missing";
            const char *e = Ath10k::configureRegulatory(_regulatory, _wmi.eepromRD, _wmi.low2, _wmi.high2, _wmi.low5, _wmi.high5);
            if (e) {
                _regulatory.status = e;
                return e;
            }
        }
        const UInt32 frameBytes = index == 2 ? Ath10k::kWMIRegdomainFrameBytes : Ath10k::kWMIRadioFrameBytes;

        state.attempted = true;
        state.startedMs = nowMs;
        state.status = "radio-prerequisite";
        if (!_wmiLive.active || !_runtimeActive || !previousDone || !previousConsumed || !_wmiInit.ready || !_wmi.rxOwned || !_runtimeCE1Armed || _dmaQuarantine || !_htcWMIControl.connected || _htcWMIControl.uplinkPipe != 3 || _htcWMIControl.maxMessageSize < Ath10k::kWMIRegdomainFrameBytes - 8 || _wmi.credits.outstanding || !_wmiTxBuffer.allocated() || !_ceSrcRings[3].allocated())
            return state.status;
        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
        state.status = "radio-ce3-state";
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead != snap.srcWriteIndex || snap.srcWriteIndex != previousNext || !_ceSrcRings[3].syncFromDevice()) {
            state.attempted = false;
            return state.status;
        }
        state.status = "radio-build";
        UInt8 *frame = static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress());
        const UInt32 param = index < 2 ? index + 1 : index;
        const UInt32 value = index < 2 ? _wmiInit.requestedChainMask : _regulatory.ceilingHalfDbm;
        const bool built = index == 2 ? Ath10k::buildWMIRegdomain(frame, static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, _regulatory) : Ath10k::buildWMIRadio(frame, static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, param, value);
        if (!built)
            return state.status;
        frame[5] = static_cast<UInt8>(index + 6);
        state.txSlot = snap.srcWriteIndex;
        state.txNext = Ath10k::ceRingNext(state.txSlot, entries);
        auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
        auto *desc = &ring[state.txSlot];
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
        desc->nbytes = static_cast<UInt16>(frameBytes);
        desc->flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2);
        OSSynchronizeIO();
        state.status = "radio-tx-sync";
        if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[3].syncForDevice())
            return state.status;
        state.status = "radio-no-credit";
        if (!_wmi.credits.reserve(frameBytes))
            return state.status;
        state.txOwned = true;
        state.status = "radio-submit-failed";
        UInt32 back = 0xffffffffu;
        const UInt32 doorbell = Ath10k::ceBaseAddress(3) + Ath10k::kCESrcWriteIndex;
        if (!_regs.write32(doorbell, state.txNext) || !_regs.read32(doorbell, back) || back != state.txNext)
            return state.status;
        state.submitted = true;
        state.status = "waiting-for-tx-and-credit";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI RADIO SUBMITTED step=%u command=0x%x param=%u value=%u sequence=%u bytes=%u\n",
                          index, index == 2 ? 0x4001 : 0x4003, param, value, index + 6, frameBytes);
    }
    if (!state.submitted)
        return state.status; // No retry after any failed attempt.
    state.elapsedMs = nowMs - state.startedMs;
    UInt32 read = 0xffffffffu;
    if (!_regs.read32(Ath10k::ceBaseAddress(3) + Ath10k::kCECurrentSrcRead, read) || (read != state.txSlot && read != state.txNext)) {
        state.status = "radio-tx-index";
        return state.status;
    }
    state.txConsumed = read == state.txNext;
    state.creditReturned = _wmi.credits.outstanding == 0;
    if (state.elapsedMs >= 5000) {
        state.status = !state.txConsumed ? "radio-tx-timeout" : (!state.creditReturned ? "radio-credit-timeout" : "radio-deadline");
        return state.status;
    }
    if (state.txConsumed && state.creditReturned) {
        state.completed = true;
        state.status = "transport-complete-rf-unconfirmed";
        // Credits prove transport completion, not application by the RF hardware.
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI RADIO TRANSPORT PASS step=%u elapsed=%llu ms; RF application unconfirmed\n",
                          index, static_cast<unsigned long long>(state.elapsedMs));
    }
    return nullptr;
}

const char *Ath10kPCIDevice::serviceWMIScanChannels(UInt64 nowMs)
{
    auto &state = _wmiScanChannels;
    if (state.completed)
        return nullptr;
    if (!state.attempted) {
        state.attempted = true;
        state.startedMs = nowMs;
        state.status = "scan-channels-prerequisite";
        if (!_wmiLive.active || !_runtimeActive || !_wmiRadio[0].completed || !_wmiRadio[1].completed || !_wmiRadio[4].completed || !_wmiRadio[4].txConsumed || !_wmiInit.ready || !_wmi.rxOwned || !_runtimeCE1Armed || _dmaQuarantine || !_htcWMIControl.connected || _htcWMIControl.uplinkPipe != 3 || _htcWMIControl.maxMessageSize < Ath10k::kWMIScanChannelsFrameBytes - 8 || _wmi.credits.outstanding || !_wmiTxBuffer.allocated() || !_ceSrcRings[3].allocated())
            return state.status;
        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
        state.status = "scan-channels-ce3-state";
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead != snap.srcWriteIndex || snap.srcWriteIndex != _wmiRadio[4].txNext || !_ceSrcRings[3].syncFromDevice()) {
            state.attempted = false;
            return state.status;
        }
        state.status = "scan-channels-build";
        if (!Ath10k::buildWMIScanChannels(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()),
                                          static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, &_regulatory))
            return state.status;
        const UInt32 frameBytes = 8 + Ath10k::htcReadLE16(static_cast<const UInt8 *>(_wmiTxBuffer.virtualAddress()) + 2);
        state.txSlot = snap.srcWriteIndex;
        state.txNext = Ath10k::ceRingNext(state.txSlot, entries);
        auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
        auto *desc = &ring[state.txSlot];
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
        desc->nbytes = static_cast<UInt16>(frameBytes);
        desc->flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2);
        OSSynchronizeIO();
        state.status = "scan-channels-tx-sync";
        if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[3].syncForDevice())
            return state.status;
        state.status = "scan-channels-no-credit";
        if (!_wmi.credits.reserve(frameBytes))
            return state.status;
        state.txOwned = true;
        state.status = "scan-channels-submit-failed";
        UInt32 back = 0xffffffffu;
        const UInt32 doorbell = Ath10k::ceBaseAddress(3) + Ath10k::kCESrcWriteIndex;
        if (!_regs.write32(doorbell, state.txNext) || !_regs.read32(doorbell, back) || back != state.txNext)
            return state.status;
        state.submitted = true;
        state.status = "waiting-for-tx-and-credit";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI SCAN_CHAN_LIST SUBMITTED channels=%u bands=2.4+5GHz passive=yes sequence=8 bytes=%u credits=%u outstanding=%u\n",
                          Ath10k::regulatoryScanCount(&_regulatory),
                          Ath10k::htcReadLE16(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()) + 2) + 8, _wmi.credits.available, _wmi.credits.outstanding);
    }
    if (!state.submitted)
        return state.status; // No retry after any failed attempt.
    state.elapsedMs = nowMs - state.startedMs;
    UInt32 read = 0xffffffffu;
    if (!_regs.read32(Ath10k::ceBaseAddress(3) + Ath10k::kCECurrentSrcRead, read) || (read != state.txSlot && read != state.txNext)) {
        state.status = "scan-channels-tx-index";
        return state.status;
    }
    state.txConsumed = read == state.txNext;
    state.creditReturned = _wmi.credits.outstanding == 0;
    if (state.elapsedMs >= 5000) {
        state.status = !state.txConsumed ? "scan-channels-tx-timeout" : (!state.creditReturned ? "scan-channels-credit-timeout" : "scan-channels-deadline");
        return state.status;
    }
    if (state.txConsumed && state.creditReturned) {
        state.completed = true;
        state.status = "transport-complete-scan-not-started";
        // Transport completion does not prove channel acceptance or scan success.
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI SCAN_CHAN_LIST TRANSPORT PASS channels=%u bands=2.4+5GHz passive=yes tx-consumed=yes credit-returned=yes elapsed=%llu ms; scan not started; channel acceptance not confirmed\n",
                          Ath10k::regulatoryScanCount(&_regulatory),
                          static_cast<unsigned long long>(state.elapsedMs));
    }
    return nullptr;
}

const char *Ath10kPCIDevice::serviceWMIScan(UInt64 nowMs)
{
    auto &state = _wmiScan;
    const bool fast = state.generation == 0;
    const bool quick = state.connectedQuick;
    const bool fastFilter = fast || quick;
    const UInt32 band = quick ? state.connectedBand : 0;
    Ath10k::RegulatoryPolicy scanPolicy = _regulatory;
    if (state.scanCountryValid) {
        const auto *requested = Ath10k::regulatoryCountry(state.scanCountry);
        if (requested)
            scanPolicy.scanCountry = requested;
    }
    if (state.completed)
        return nullptr;
    if (!_ethernetAdapter.wifiEnabled())
        state.cancelRequested = true;

    // A client may close or cancel before the first worker tick. There is no
    // CE/DMA ownership in this case, so complete locally without submitting a
    // START_SCAN command merely to cancel it again.
    if (state.cancelRequested && !state.attempted) {
        state.attempted = true;
        state.startedMs = nowMs;
        state.elapsedMs = 0;
        state.cancelTimerArmed = true;
        state.cancelStartedMs = nowMs;
        state.cancelElapsedMs = 0;
        state.completed = true;
        state.status = "scan-cancelled-before-submit";
        return nullptr;
    }
    if (state.cancelRequested && !state.cancelTimerArmed) {
        state.cancelTimerArmed = true;
        state.cancelStartedMs = nowMs;
        state.cancelElapsedMs = 0;
    }
    if (!state.attempted && (_connection.stats.step || _connection.maintenance.step || _connection.radio.step || _connection.radio.appliedPS))
        return nullptr;
    if (!state.attempted) {
        state.attempted = true;
        state.startedMs = nowMs;
        state.status = "scan-prerequisite";
        if (!_wmiLive.active || !_runtimeActive || !_wmiScanChannels.completed || !_wmiScanChannels.txConsumed || !_wmiInit.ready || !_wmi.rxOwned || !_runtimeCE1Armed || _dmaQuarantine || !_htcWMIControl.connected || _htcWMIControl.uplinkPipe != 3 || _htcWMIControl.maxMessageSize < Ath10k::kWMIScanFrameBytes - 8 || _wmi.credits.outstanding || !_wmiTxBuffer.allocated() || !_ceSrcRings[3].allocated())
            return state.status;

        state.activeProbe = quick && Ath10k::regulatoryQuickScanActive(scanPolicy, band);
        state.plannedMask = Ath10k::regulatoryScanMaskForModeBand(&scanPolicy, fastFilter, band, state.activeProbe);
        const UInt32 plannedChannels = Ath10k::wmiScanMaskCount(state.plannedMask);
        if (!plannedChannels) {
            // No legal channels is a scan result, not a failed WMI runtime.
            // No descriptor, credit or DMA ownership has been acquired.
            state.failed = true;
            state.completed = true;
            state.status = "scan-no-legal-channels";
            ATH10K_LOG_WARN("scan", "no-legal-channels generation=%u country=%s", state.generation,
                            scanPolicy.country ? scanPolicy.country->alpha2 : "unknown");
            return nullptr;
        }

        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
        state.status = "scan-ce3-state";
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead != snap.srcWriteIndex || (!state.generation && snap.srcWriteIndex != _wmiScanChannels.txNext) || !_ceSrcRings[3].syncFromDevice()) {
            state.attempted = false;
            return state.status;
        }
        state.status = "scan-build";
        if (!Ath10k::buildWMIScan(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()),
                                  static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, state.id, _connection.stage == Ath10k::LinkStage::Connected, &scanPolicy, fastFilter, band, state.activeProbe))
            return state.status;
        const UInt32 frameBytes = 8 + Ath10k::htcReadLE16(static_cast<const UInt8 *>(_wmiTxBuffer.virtualAddress()) + 2);
        state.txSlot = snap.srcWriteIndex;
        state.txNext = Ath10k::ceRingNext(state.txSlot, entries);
        auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
        auto *desc = &ring[state.txSlot];
        bzero(desc, sizeof(*desc));
        desc->address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
        desc->nbytes = static_cast<UInt16>(frameBytes);
        desc->flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2);
        OSSynchronizeIO();
        state.status = "scan-tx-sync";
        if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[3].syncForDevice())
            return state.status;
        state.status = "scan-no-credit";
        if (!_wmi.credits.reserve(frameBytes))
            return state.status;
        state.txOwned = true;
        state.status = "scan-submit-failed";
        UInt32 back = 0xffffffffu;
        const UInt32 doorbell = Ath10k::ceBaseAddress(3) + Ath10k::kCESrcWriteIndex;
        if (!_regs.write32(doorbell, state.txNext) || !_regs.read32(doorbell, back) || back != state.txNext)
            return state.status;
        state.submitted = true;
        state.status = "waiting-for-scan-events";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI START_SCAN SUBMITTED id=0x%x request=0xa001 vdev=0 mode=%s channels=%u dwell=%u passive=%s sequence=9 bytes=%u credits=%u outstanding=%u\n",
                          state.id, quick ? "connected-fast" : (fast ? "initial-fast" : "manual-full"),
                          plannedChannels,
                          state.activeProbe ? 150u : (_connection.stage == Ath10k::LinkStage::Connected ? 150u : (fast ? Ath10k::kWMIScanFastDwellMs : Ath10k::kWMIScanDwellMs)),
                          state.activeProbe ? "no" : "yes",
                          Ath10k::htcReadLE16(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()) + 2) + 8, _wmi.credits.available, _wmi.credits.outstanding);
    }
    if (!state.submitted)
        return state.status; // No retry after any failed transport attempt.

    state.elapsedMs = nowMs >= state.startedMs ? nowMs - state.startedMs : 0;
    state.cancelElapsedMs = state.cancelTimerArmed && nowMs >= state.cancelStartedMs
        ? nowMs - state.cancelStartedMs
        : 0;

    UInt32 read = 0xffffffffu;
    if (!state.txConsumed) {
        if (!_regs.read32(Ath10k::ceBaseAddress(3) + Ath10k::kCECurrentSrcRead, read) || (read != state.txSlot && read != state.txNext)) {
            state.status = "scan-tx-index";
            return state.status;
        }
        state.txConsumed = read == state.txNext;
    }
    // Keep the START_SCAN credit result immutable once STOP_SCAN has been
    // submitted; STOP_SCAN has its own independently tracked credit flag.
    if (!state.stopSubmitted && !state.creditReturned)
        state.creditReturned = _wmi.credits.outstanding == 0;
    if (state.txConsumed && state.creditReturned && !state.stopSubmitted)
        state.txOwned = false;

    const char *cancelWait = nullptr;
    if (state.cancelRequested && !state.terminal && !state.stopSubmitted) {
        if (!state.txConsumed) {
            cancelWait = "start-tx";
            state.status = "scan-cancel-wait-start-tx";
        } else if (!state.creditReturned) {
            cancelWait = "start-credit";
            state.status = "scan-cancel-wait-start-credit";
        } else if (_connection.wmiOwned || _wmi.credits.outstanding || _connection.stats.step || _connection.maintenance.step || _connection.radio.step) {
            cancelWait = "wmi-owned";
            state.status = "scan-stop-wait-wmi";
        } else {
            Ath10k::CESnapshot snap {};
            const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
            // Validate DMA storage and hardware indices before touching the ring.
            if (!_wmiTxBuffer.allocated() || !_ceSrcRings[3].allocated() || !_wmiTxBuffer.virtualAddress() || !_ceSrcRings[3].virtualAddress() || _wmiTxBuffer.length() < 32 || _ceSrcRings[3].bytes() < entries * sizeof(Ath10k::CEDescriptor32) || !Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex >= entries || snap.currentSrcRead >= entries)
                return "scan-stop-ce3-state";
            if (snap.currentSrcRead != snap.srcWriteIndex) {
                cancelWait = "ring-busy";
                state.status = "scan-stop-wait-ring";
            } else if (state.cancelElapsedMs < Ath10k::kWMIScanStopHostMs) {
                if (!_ceSrcRings[3].syncFromDevice())
                    return "scan-stop-ce3-sync";
                if (!Ath10k::buildWMIStopScan(static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress()), static_cast<UInt32>(_wmiTxBuffer.length()), _htcWMIControl.endpoint, state.id, static_cast<UInt8>(_connection.wmiSequence++)))
                    return "scan-stop-build";
                state.stopSlot = snap.srcWriteIndex;
                state.stopNext = Ath10k::ceRingNext(snap.srcWriteIndex, entries);
                auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
                auto &desc = ring[snap.srcWriteIndex];
                bzero(&desc, sizeof(desc));
                desc.address = static_cast<UInt32>(_wmiTxBuffer.dmaAddress());
                desc.nbytes = 32;
                desc.flags = static_cast<UInt16>(_htcWMIControl.endpoint << 2);
                if (!_wmiTxBuffer.syncForDevice() || !_ceSrcRings[3].syncForDevice() || !_wmi.credits.reserve(32))
                    return "scan-stop-sync";
                state.txOwned = true;
                state.stopCreditReturned = false;
                UInt32 back = 0;
                const UInt32 doorbell = Ath10k::ceBaseAddress(3) + Ath10k::kCESrcWriteIndex;
                if (!_regs.write32(doorbell, state.stopNext) || !_regs.read32(doorbell, back) || back != state.stopNext)
                    return "scan-stop-doorbell";
                state.stopSubmitted = true;
                state.status = "scan-stop-submitted";
            }
        }
    }

    // Once released, CE3 and the credit pool may be used by other WMI work.
    // Never revalidate a descriptor or credit that this scan no longer owns.
    if (state.stopSubmitted && state.txOwned) {
        Ath10k::CESnapshot snap {};
        const UInt32 entries = Ath10k::kCEHostConfig[3].srcEntries;
        if (!_ceSrcRings[3].allocated() || !_ceSrcRings[3].virtualAddress() || state.stopSlot >= entries || state.stopNext >= entries || !Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex != state.stopNext || snap.currentSrcRead >= entries || (state.stopConsumed ? snap.currentSrcRead != state.stopNext : (snap.currentSrcRead != state.stopSlot && snap.currentSrcRead != state.stopNext)))
            return "scan-stop-index";
        if (!state.stopConsumed && snap.currentSrcRead == state.stopNext) {
            if (!_ceSrcRings[3].syncFromDevice())
                return "scan-stop-ce3-sync";
            state.stopConsumed = true;
        }
        // Credits may be returned before or after CE3 consumes the descriptor.
        // Do not release the shared TX buffer until both observations agree.
        if (!state.stopCreditReturned)
            state.stopCreditReturned = _wmi.credits.outstanding == 0;
        if (state.stopConsumed && state.stopCreditReturned)
            state.txOwned = false;
        else if (!state.stopConsumed) {
            cancelWait = "stop-tx";
            state.status = "scan-stop-wait-tx";
        } else {
            cancelWait = "stop-credit";
            state.status = "scan-stop-wait-credit";
        }
    }

    const bool transportComplete = !state.txOwned && state.txConsumed && state.creditReturned && (state.started || state.cancelRequested || state.failed) && state.terminal && (!state.stopSubmitted || (state.stopConsumed && state.stopCreditReturned));
    if (transportComplete) {
        state.completed = true;
        // A finished cancellation is a completed scan, not a pending one.
        // The Connect gate rejects on a lingering cancelRequested flag; a
        // disconnect that cancelled an in-flight scan would otherwise block
        // the next connect forever until some later scan reset the state.
        const bool cancelled = state.cancelRequested;
        state.cancelRequested = false;
        if (!cancelled && !state.failed) {
            // Completed sweep: replace the live cache with this sweep's list
            // (the pending list already holds the connected BSS when online).
            _wmiBSS = _wmiScanPending;
        }
        // A cancelled or failed sweep keeps the live cache as-is: it still
        // holds the previous scan's list merged with whatever was heard, so
        // the next Connect finds the configured BSS.
        Ath10k::resetInPlace(_wmiScanPending);
        if (state.failed) {
            // A well-formed terminal failure is a failed scan, not a failed
            // WMI runtime. CE3 and HTC ownership are already fully returned.
            state.status = "scan-firmware-failed";
            ATH10K_LOG_WARN("scan", "firmware-failed id=0x%x events=%u mgmt=%u channel-info=%u visited=0x%llx elapsed-ms=%llu; runtime remains active",
                            state.id, state.eventCount, state.mgmtCount, state.channelInfoCount,
                            static_cast<unsigned long long>(state.visitedMask),
                            static_cast<unsigned long long>(state.elapsedMs));
        } else {
            state.status = cancelled ? "scan-cancelled" : "scan-completed";
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI START_SCAN PASS id=0x%x mode=%s planned=%u visited=%u coverage=%u%% coverage-status=%s dwell=%u passive=%s started=%s completed=yes reason=%u tx-consumed=yes credit-returned=yes elapsed=%llu ms\n",
                              state.id, quick ? "connected-fast" : (fast ? "initial-fast" : "manual-full"),
                              Ath10k::wmiScanMaskCount(state.plannedMask),
                              Ath10k::wmiScanVisitedPlannedCount(state.plannedMask, state.visitedMask),
                              Ath10k::wmiScanCoveragePercent(state.plannedMask, state.visitedMask),
                              Ath10k::wmiScanCoverageStatus(state),
                              state.activeProbe ? 150u : (_connection.stage == Ath10k::LinkStage::Connected ? 150u : (fast ? Ath10k::kWMIScanFastDwellMs : Ath10k::kWMIScanDwellMs)),
                              state.activeProbe ? "no" : "yes", state.started ? "yes" : "no", state.reason,
                              static_cast<unsigned long long>(state.elapsedMs));
        }
        return nullptr;
    }

    if (state.cancelRequested && state.cancelTimerArmed && state.cancelElapsedMs >= Ath10k::kWMIScanStopHostMs) {
        if (!state.txConsumed)
            state.status = "scan-cancel-start-tx-timeout";
        else if (!state.creditReturned)
            state.status = "scan-cancel-start-credit-timeout";
        else if (state.stopSubmitted && !state.stopConsumed)
            state.status = "scan-stop-tx-timeout";
        else if (state.stopSubmitted && !state.stopCreditReturned)
            state.status = "scan-stop-credit-timeout";
        else if (cancelWait && !strcmp(cancelWait, "wmi-owned"))
            state.status = "scan-stop-wmi-busy-timeout";
        else if (cancelWait && !strcmp(cancelWait, "ring-busy"))
            state.status = "scan-stop-ring-busy-timeout";
        else if (!state.stopSubmitted)
            state.status = "scan-stop-submit-timeout";
        else
            state.status = "scan-stop-event-timeout";
        ATH10K_LOG_ERROR("scan", "cancel-timeout status=%s id=0x%x cancel-elapsed-ms=%llu tx-consumed=%u credit-returned=%u stop-submitted=%u stop-consumed=%u stop-credit-returned=%u terminal=%u",
                         state.status, state.id, static_cast<unsigned long long>(state.cancelElapsedMs), state.txConsumed,
                         state.creditReturned, state.stopSubmitted, state.stopConsumed, state.stopCreditReturned, state.terminal);
        return state.status;
    }

    // Uncancelled scans retain the original 35-second deadline. Cancelled
    // scans instead use the bounded cancellation drain window above.
    if (!state.cancelRequested && state.elapsedMs >= Ath10k::kWMIScanHostMs) {
        state.status = !state.txConsumed ? "scan-tx-timeout" : (!state.creditReturned ? "scan-credit-timeout" : (!state.started ? "scan-start-timeout" : "scan-completion-timeout"));
        ATH10K_LOG_ERROR("scan", "timeout status=%s id=0x%x elapsed-ms=%llu tx-consumed=%u credit-returned=%u started=%u terminal=%u events=%u",
                         state.status, state.id, static_cast<unsigned long long>(state.elapsedMs), state.txConsumed,
                         state.creditReturned, state.started, state.terminal, state.eventCount);
        return state.status;
    }
    return nullptr;
}

const char *Ath10kPCIDevice::drainWMIRuntime()
{
    if (!_wmiLive.active || !_runtimeActive || _dmaQuarantine)
        return "runtime-not-active";
    ++_wmiLive.polls;
    const auto fwIndicatorResult = _regs.read32Result(Ath10k::kQca6174RegisterLayout.fwIndicatorAddress, _boot.fwIndicator);
    if (fwIndicatorResult == Ath10kRegisterIO::AccessResult::Deferred) {
        _wmiLive.mmioDeferred = true;
        return nullptr;
    }
    if (fwIndicatorResult != Ath10kRegisterIO::AccessResult::Granted || _boot.fwIndicator == 0xffffffffu)
        return "runtime-mmio-failed";
    if (_boot.fwIndicator & Ath10k::kFwIndicatorEventPending) {
        _boot.firmwareCrash = true;
        ATH10K_LOG_ERROR("wmi", "firmware-crash stage=runtime indicator=0x%08x polls=%u rx=%u rejected=%u",
                         _boot.fwIndicator, _wmiLive.polls, _wmiLive.rxCount, _wmiLive.rejected);
        return "runtime-firmware-crash";
    }
    const UInt64 nowMs = Ath10k::uptimeNS() / 1000000u;
    if (_wmiLive.ce1RepostPending) {
        bool retryable = false;
        const bool reposted = _ce1RxPool.active() ? flushCE1RxPool(retryable)
                                                  : htcRepostRuntimeReceive();
        if (!reposted) {
            if (_ce1RxPool.active())
                _wmiLive.ce1RepostRetryable = retryable;
            if (_wmiLive.ce1RepostRetryable && nowMs >= _wmiLive.ce1RepostSinceMs && nowMs - _wmiLive.ce1RepostSinceMs < Ath10k::kRuntimeStateRetryMs)
                return nullptr;
            return "runtime-ce1-repost";
        }
        _wmiLive.ce1RepostPending = false;
        _wmiLive.ce1RepostSinceMs = 0;
        _wmiLive.ce1RepostRetryable = false;
    }
    if (_wmiLive.ce2RepostPending) {
        if (!repostWMIBuffer()) {
            if (_wmiLive.ce2RepostRetryable && nowMs >= _wmiLive.ce2RepostSinceMs && nowMs - _wmiLive.ce2RepostSinceMs < Ath10k::kRuntimeStateRetryMs)
                return nullptr;
            return "runtime-ce2-repost";
        }
        _wmiLive.ce2RepostPending = false;
        _wmiLive.ce2RepostSinceMs = 0;
    }
    UInt32 consumed = 0;
    UInt32 ce1Batch = 0;
    const UInt32 wmiQuota = Ath10k::kRuntimeServiceQuota[Ath10k::runtimeServiceIndex(Ath10k::RuntimeServiceClass::WMI)];
    const UInt64 wmiDeadlineNS = _service.deadlineFor(Ath10k::RuntimeServiceClass::WMI, Ath10k::uptimeNS());
    bool timeExpired = false;
    // CE1 使用独立接收池（可批量重投递）；CE2 仍是一个可复用 WMI Buffer。
    // 有界 drain：条目配额 + 本轮 WMI 时间片，任一用尽都必须让出给 RX/TX。
    while (consumed < wmiQuota) {
        if (Ath10k::RuntimeServiceState::expiredAt(wmiDeadlineNS, Ath10k::uptimeNS())) {
            timeExpired = true;
            break;
        }
        bool progress = false;
        for (UInt32 ce = 1; ce <= 2 && consumed < wmiQuota; ++ce) {
            const bool pooled = ce == 1 && _ce1RxPool.active();
            const UInt32 slot = pooled ? _ce1RxPool.consumerSlot() : (ce == 1 ? _runtimeRxSlot : _wmi.slot);
            auto &buffer = pooled ? ce1RxBuffer(_ce1RxPool.consumerBuffer())
                                  : (ce == 1 ? _htcReadyBuffer : _wmiRxBuffer);
            if (!buffer.allocated() || !_ceDstRings[ce].allocated() || slot >= Ath10k::kCEHostConfig[ce].dstEntries || !_ceDstRings[ce].syncFromDevice())
                return "runtime-rx-ring";
            auto *ring = reinterpret_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[ce].virtualAddress());
            const UInt32 bytes = ring[slot].nbytes;
            if (!bytes)
                continue;
            _wmiLive.lastBytes = bytes;
            if (ring[slot].address != static_cast<UInt32>(buffer.dmaAddress()) || bytes < 8 || bytes > buffer.length() || !buffer.syncFromDevice()) {
                if (pooled)
                    _ce1RxPool.drop();
                return "runtime-rx-descriptor";
            }
            const auto *raw = reinterpret_cast<const UInt8 *>(buffer.virtualAddress());
            const UInt32 payload = Ath10k::htcReadLE16(raw + 2);
            const UInt32 trailer = (raw[1] & Ath10k::kHTCTrailerPresent) ? raw[4] : 0;
            _wmiLive.lastEventId = bytes >= 12 && payload >= trailer + 4 && raw[0] == _htcWMIControl.endpoint
                ? Ath10k::wmiReadLE32(raw + 8) & 0xffffffu
                : 0;
            ++_wmiLive.rawCount;
            if (ce == 1) {
                ++_wmiLive.rawCE1;
                _wmiLive.lastEndpointCE1 = raw[0];
                _wmiLive.lastPayloadByteCE1 = payload >= trailer + 1 && bytes >= 9 ? raw[8] : 0xffffffffu;
            } else {
                ++_wmiLive.rawCE2;
                _wmiLive.lastEndpointCE2 = raw[0];
                _wmiLive.lastPayloadByteCE2 = payload >= trailer + 1 && bytes >= 9 ? raw[8] : 0xffffffffu;
            }
            if (_wmiLive.lastEventId == 0x7001)
                ++_wmiLive.rawMgmt;
            // Bound diagnostic volume; log headers only, never SSID/packet contents.
            if (_wmiLive.rawCount <= 64)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI RX ENVELOPE CE%u endpoint=%u id=0x%x bytes=%u payload=%u trailer=%u\n",
                                  ce, raw[0], _wmiLive.lastEventId, bytes, payload, trailer);
            // INIT has already completed; a second READY is not a new success.
            if (_wmiLive.lastEventId == 2)
                return "runtime-unexpected-ready";
            const bool isHTT = _htcHTTData.connected && raw[0] == _htcHTTData.endpoint;
            const char *error = isHTT ? Ath10k::parseHTTSetup(raw, bytes, _htcHTTData.endpoint, _wmi.credits, _rxSetup, &_connection, Ath10k::uptimeNS()) : Ath10k::parseWMIInitResponse(raw, bytes, _htcWMIControl.endpoint, _wmi.credits, _wmiEvents, (_connection.stats.step == 2 || _connection.maintenance.step == 8 || _connection.radio.step == 8 || _connection.csa.phase == Ath10k::ChannelSwitchPhase::Barrier || _connection.disconnect == Ath10k::DisconnectStage::Barrier || _connection.stage == Ath10k::LinkStage::Barrier || (_connection.secure && _connection.securityPhase == 4)) ? &_connectionEcho : ((_rxSetup.attempted && _rxSetup.stage == 2) ? &_filterEcho : &_wmiEcho), &_wmiScan, &_wmiScanPending, _rxSetup.attempted && (_rxSetup.stage > 1 || (_rxSetup.stage == 1 && _rxSetup.submitted)), &_connection, &_wmiBSS, Ath10k::uptimeNS());
            const bool httMessage = isHTT && bytes >= 9 && payload >= trailer + 1;
            if (httMessage)
                Ath10k::recordHTTRuntimeFrame(_wmiLive, ce, raw[0], bytes,
                                              payload - trailer, raw[8], error);
            if (httMessage && !error && _rxSetup.messages <= 16)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: HTT RX type=0x%x bytes=%u version=%u.%u\n", _rxSetup.lastType, bytes, _rxSetup.major, _rxSetup.minor);
            if (httMessage && !error && (raw[8] == 3 || raw[8] == 4) && _connection.diagnostics.maps + _connection.diagnostics.unmaps <= 128) {
                const auto &d = _connection.diagnostics;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] peer-state=%s id=%u vdev=%u mac=%02x:%02x:%02x:%02x:%02x:%02x own=%s count=%u->%u stage=%u security=%u disconnect=%u first-error=%s last-cmd=0x%x\n",
                                  raw[8] == 3 ? "MAP" : "UNMAP", d.peer, d.vdev, d.peerMAC[0], d.peerMAC[1], d.peerMAC[2], d.peerMAC[3], d.peerMAC[4], d.peerMAC[5],
                                  d.own ? "yes" : "no", d.peerBefore, d.peerAfter, static_cast<UInt32>(_connection.stage), _connection.securityPhase,
                                  static_cast<UInt32>(_connection.disconnect), _connection.error, d.lastCommand);
            }
            if (httMessage && !error && raw[8] == 0xb && _connection.securityInd.received <= 16) {
                const auto &d = _connection.securityInd;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: [connection] security-indication peer=%u flags=0x%02x disconnect=%u mapped=%s retired=%s ack=%s action=%s\n",
                                  d.peer, d.flags, d.disconnect, d.mapped ? "yes" : "no", d.retired ? "yes" : "no", d.ack ? "yes" : "no", d.action);
            }
            if (error) {
                ++_wmiLive.rejected;
                const char hex[] = "0123456789abcdef";
                char prefix[129] {};
                const UInt32 prefixBytes = isHTT && bytes > 8 && raw[8] == 0xb ? 12 : 64;
                for (UInt32 i = 0; i < bytes && i < prefixBytes; ++i) {
                    prefix[2 * i] = hex[raw[i] >> 4];
                    prefix[2 * i + 1] = hex[raw[i] & 15];
                }
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: WMI RUNTIME RX REJECT CE%u id=0x%x bytes=%u prefix=%s error=%s\n",
                                  ce, _wmiLive.lastEventId, bytes, prefix, error);
                return error;
            }
            ++_wmiLive.rxCount;
            ++consumed;
            _service.pass.served[Ath10k::runtimeServiceIndex(Ath10k::RuntimeServiceClass::WMI)] = consumed;
            progress = true;
            if (!isHTT && _wmiEvents.lastEventId == 0x3001)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI SCAN EVENT type=0x%x reason=%u freq=%u count=%u\n",
                                  _wmiScan.lastType, _wmiScan.reason, _wmiScan.frequency, _wmiScan.eventCount);
            if (!isHTT && _wmiEvents.lastEventId == 0x1d019)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI RUNTIME PKGID count=%u value=0x%08x\n",
                                  _wmiEvents.pkgIdCount, _wmiEvents.pkgId);
            if (!isHTT && _wmiEvents.lastEventId == 0x16006)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI RUNTIME DIAG SUPPORTED count=%u entries=%u\n",
                                  _wmiEvents.diagSupportedCount, _wmiEvents.diagSupportedEntries);
            if (ce == 1) {
                ++_runtimeRxCompletedCount;
                _runtimeLastRxBytes = bytes;
                if (pooled) {
                    // 只推进 consumer 索引；描述符与 doorbell 在批末统一提交。
                    if (!_ce1RxPool.complete(slot, Ath10k::uptimeNS()))
                        return "runtime-ce1-pool-ownership";
                    _runtimeRxSlot = _ce1RxPool.consumerSlot();
                    if (++ce1Batch >= kCE1RxRepostBatch) {
                        bool retryable = false;
                        if (!flushCE1RxPool(retryable)) {
                            if (retryable) {
                                _wmiLive.ce1RepostPending = true;
                                _wmiLive.ce1RepostRetryable = true;
                                _wmiLive.ce1RepostSinceMs = nowMs;
                                return nullptr;
                            }
                            return "runtime-ce1-repost";
                        }
                        ce1Batch = 0;
                    }
                } else if (!htcRepostRuntimeReceive()) {
                    if (_wmiLive.ce1RepostRetryable) {
                        _wmiLive.ce1RepostPending = true;
                        _wmiLive.ce1RepostSinceMs = nowMs;
                        return nullptr;
                    }
                    return "runtime-ce1-repost";
                }
            } else if (!repostWMIBuffer()) {
                if (_wmiLive.ce2RepostRetryable) {
                    _wmiLive.ce2RepostPending = true;
                    _wmiLive.ce2RepostSinceMs = nowMs;
                    return nullptr;
                }
                return "runtime-ce2-repost";
            }
        }
        if (!progress)
            break;
    }
    if (ce1Batch) {
        bool retryable = false;
        if (!flushCE1RxPool(retryable)) {
            if (retryable) {
                // 已消费的 Buffer 保留在池内待下次投递；事件不会被重复解析。
                _wmiLive.ce1RepostPending = true;
                _wmiLive.ce1RepostRetryable = true;
                _wmiLive.ce1RepostSinceMs = nowMs;
                return nullptr;
            }
            return "runtime-ce1-repost";
        }
    }
    if (consumed == wmiQuota) {
        ++_wmiLive.budgetHits;
        _service.pass.remaining[Ath10k::runtimeServiceIndex(Ath10k::RuntimeServiceClass::WMI)] = true;
    }
    if (timeExpired)
        _service.truncate(Ath10k::RuntimeServiceClass::WMI);
    return nullptr;
}

const char *Ath10kPCIDevice::submitNetworkCE(UInt32 ce, Ath10kDMABuffer &buffer, UInt32 bytes, UInt32 &next)
{
    Ath10k::CESnapshot snapshot {};
    const UInt32 entries = Ath10k::kCEHostConfig[ce].srcEntries;
    if (!bytes || bytes > Ath10k::kCEHostConfig[ce].srcSizeMax || !Ath10k::dmaSpan32(buffer.dmaAddress(), bytes)) {
        ATH10K_LOG_WARN_RL("wmi", 64, "ce-size-invalid ce=%u bytes=%u address=0x%llx",
                           ce, bytes, static_cast<unsigned long long>(buffer.dmaAddress()));
        return "connection-ce-size";
    }
    if (!Ath10k::readCESnapshot(_regs, ce, snapshot) || !validateBMIPipeStructure(ce, snapshot) || snapshot.srcWriteIndex >= entries || snapshot.currentSrcRead != snapshot.srcWriteIndex || !_ceSrcRings[ce].syncFromDevice()) {
        ATH10K_LOG_WARN_RL("wmi", 64, "ce-not-idle ce=%u write=%u read=%u entries=%u",
                           ce, snapshot.srcWriteIndex, snapshot.currentSrcRead, entries);
        return "connection-ce-not-idle";
    }
    auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[ce].virtualAddress());
    auto &desc = ring[snapshot.srcWriteIndex];
    bzero(&desc, sizeof(desc));
    desc.address = static_cast<UInt32>(buffer.dmaAddress());
    desc.nbytes = static_cast<UInt16>(bytes);
    desc.flags = static_cast<UInt16>((ce == 3 ? _htcWMIControl.endpoint : _htcHTTData.endpoint) << 2);
    if (!buffer.syncForDevice() || !_ceSrcRings[ce].syncForDevice()) {
        ATH10K_LOG_ERROR_RL("wmi", 64, "ce-sync-failed ce=%u bytes=%u", ce, bytes);
        return "connection-ce-sync";
    }
    if (ce == 3 && !_wmi.credits.reserve(bytes)) {
        ATH10K_LOG_WARN_RL("wmi", 64, "credit-exhausted available=%u outstanding=%u size=%u bytes=%u",
                           _wmi.credits.available, _wmi.credits.outstanding, _wmi.credits.size, bytes);
        return "connection-wmi-credit";
    }
    next = Ath10k::ceRingNext(snapshot.srcWriteIndex, entries);
    // Ownership begins before the doorbell, including ambiguous MMIO failures.
    if (ce == 3)
        _connection.wmiOwned = true;
    else
        _connection.txOwned = true;
    if (ce == 3 && bytes >= 12) {
        auto &d = _connection.diagnostics;
        d.lastCommand = Ath10k::connLE32(static_cast<const UInt8 *>(buffer.virtualAddress()) + 8) & 0xffffffu;
        if (d.lastCommand == 0x6005 && bytes >= 92) {
            const auto *f = static_cast<const UInt8 *>(buffer.virtualAddress());
            const UInt32 flags = Ath10k::connLE32(f + 36);
            auto &m = _connection.maintenance;
            m.peerRatesValid = true;
            m.peerNSS = static_cast<UInt8>(Ath10k::connLE32(f + 64));
            m.peerWidth = flags & 0x04000000u ? 80 : (flags & 0x2000u ? 40 : 20);
        }
        ++d.commands;
        d.lastCommandStage = static_cast<UInt32>(_connection.stage);
        d.lastCommandSecurity = _connection.securityPhase;
        d.lastCommandDisconnect = static_cast<UInt32>(_connection.disconnect);
        d.lastCommandAP = _connection.maintenance.step;
        d.lastCommandRadio = _connection.radio.step;
        if (d.commands <= 192)
            ATH10K_LOG_VERBOSE("wmi-cmd", "submit cmd=0x%x stage=%u security=%u disconnect=%u ap-step=%u radio-step=%u peers=%u credit-pending=%u",
                               d.lastCommand, d.lastCommandStage, d.lastCommandSecurity, d.lastCommandDisconnect, d.lastCommandAP, d.lastCommandRadio,
                               _connection.peerCount, _wmi.credits.outstanding);
    }
    OSSynchronizeIO();
    UInt32 value = 0xffffffffu;
    const UInt32 doorbell = Ath10k::ceBaseAddress(ce) + Ath10k::kCESrcWriteIndex;
    if (!_regs.write32(doorbell, next) || !_regs.read32(doorbell, value) || value != next)
        return "connection-ce-doorbell";
    return nullptr;
}
const char *Ath10kPCIDevice::submitNetworkPacket(const UInt8 *data, UInt32 bytes, bool mgmt, UInt64 nowMs)
{
    if (powerIOBlocked() || _connection.maintenance.step || _connection.csa.blocked || _connection.radio.blocked || _connection.radio.powerBlocked || _connection.txOwned || _connection.dataPending || !_wmiLive.active || _dmaQuarantine)
        return "connection-tx-busy";
    if (!_packetBuffer.allocated() && !_packetBuffer.allocate(2048, 128, _dmaMapper, Ath10kDMABuffer::Role::Payload))
        return "packet-allocation";
    if (!_packetCommand.allocated() && !_packetCommand.allocate(256, 128, _dmaMapper))
        return "packet-command-allocation";
    if (!_packetFragments.allocated() && !_packetFragments.allocate(16, 16, _dmaMapper))
        return "packet-fragment-allocation";
    if (!Ath10k::dmaSpan32(_packetBuffer.dmaAddress(), 2048) || !Ath10k::dmaSpan32(_packetFragments.dmaAddress(), 16))
        return "packet-dma-span";
    if (!data || bytes < 14 || bytes > Ath10k::kEthernetFrameMax || (!mgmt && !Ath10k::ethernetFrameAllowed(data, bytes)))
        return "packet-size";
    bzero(_packetBuffer.virtualAddress(), 2048);
    bcopy(data, _packetBuffer.virtualAddress(), bytes);
    auto *frags = static_cast<UInt8 *>(_packetFragments.virtualAddress());
    bzero(frags, 16);
    Ath10k::htcWriteLE32(frags, static_cast<UInt32>(_packetBuffer.dmaAddress()));
    Ath10k::htcWriteLE32(frags + 4, bytes);
    // Firmware has 1056 descriptor IDs configured. Rotate IDs even with one
    // packet in flight so a late duplicate cannot complete the next packet.
    _connection.txId = static_cast<UInt16>((_connection.txId + 1) % 1056);
    _connection.txComplete = false;
    _connection.txStatus = 0;
    _connection.txManagement = mgmt;
    _connection.lastTxSpectrum = mgmt && _connection.spectrum.inFlight && data == _connection.spectrum.frame;
    _connection.lastTxProbe = mgmt && _connection.probe.active && bytes >= 24 && Ath10k::htcReadLE16(data) == 0x40;
    UInt32 length = Ath10k::buildHTTPacket(static_cast<UInt8 *>(_packetCommand.virtualAddress()), 256, data, bytes,
                                           static_cast<UInt32>(_packetBuffer.dmaAddress()), static_cast<UInt32>(_packetFragments.dmaAddress()),
                                           _htcHTTData.endpoint, _connection, mgmt);
    if (!length || !_packetBuffer.syncForDevice() || !_packetFragments.syncForDevice())
        return "packet-sync";
    _connection.lastTxEAPOL = !mgmt && bytes >= 14 && data[12] == 0x88 && data[13] == 0x8e;
    _connection.txSinceMs = nowMs;
    const char *error = submitNetworkCE(4, _packetCommand, length, _connection.txNext);
    if (!error)
        ++_connection.httSequence;
    return error;
}
const char *Ath10kPCIDevice::serviceConnection(UInt64 nowMs)
{
    using Ath10k::LinkStage;
    auto &s = _connection;
    if (s.stage == LinkStage::Disabled)
        return nullptr;
    if (s.diagnostics.mlmeCount != s.diagnostics.mlmeLogged) {
        auto &d = s.diagnostics;
        d.mlmeLogged = d.mlmeCount;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] ap-mlme subtype=0x%02x reason=%u rx-channel=%u stage=%u security=%u peers=%u first-error=%s\n",
                          d.mlmeSubtype, d.mlmeReason, d.mlmeChannel, static_cast<UInt32>(s.stage), s.securityPhase, s.peerCount, s.error);
    }
    const char *dataError = serviceDataTX(nowMs);
    if (dataError)
        return dataError;
    // Only an unsubmitted AP drain can be deferred. A competing transaction
    // may own the worker for seconds; its time is not an AP drain timeout.
    if (!s.maintenance.step && s.maintenance.draining && (s.eapolPause || s.rekeyKind || !s.portAuthorized || s.stats.step || s.radio.step || s.radio.blocked || s.radio.powerBlocked || s.csa.phase != Ath10k::ChannelSwitchPhase::Idle || s.probe.active || !_wmiScan.completed)) {
        s.maintenance.draining = false;
        s.maintenance.sinceMs = 0;
    }
    if (s.stage == LinkStage::Failed && s.disconnect == Ath10k::DisconnectStage::None) {
        if (s.cancelRequested || (s.error && (!strcmp(s.error, "authentication-rejected") || !strcmp(s.error, "association-rejected") || !strcmp(s.error, "ap-disconnected") || !strcmp(s.error, "peer-unmapped") || !strcmp(s.error, "vdev-start-rejected"))))
            s.cancelRequested = true;
        else
            return s.error;
    }
    if (s.txOwned) {
        Ath10k::CESnapshot snapshot {};
        if (!Ath10k::readCESnapshot(_regs, 4, snapshot) || !validateBMIPipeStructure(4, snapshot) || snapshot.srcWriteIndex != s.txNext)
            return "packet-ce-state";
        if (snapshot.currentSrcRead == s.txNext && s.txComplete) {
            if (!_packetCommand.syncFromDevice() || !_ceSrcRings[4].syncFromDevice())
                return "packet-completion-sync";
            s.txOwned = false;
            if (s.txStatus) {
                if (s.lastTxEAPOL)
                    s.eapolTxFailed = true;
                ++s.txErrors;
                if (s.txManagement && !s.lastTxProbe && !s.lastTxSpectrum) {
                    const bool mlme = s.stage == LinkStage::Auth || s.stage == LinkStage::Assoc;
                    const bool reply = s.stage == LinkStage::Auth ? s.authReply : s.assocReply;
                    ATH10K_LOG_WARN("tx", "mgmt-status status=%u stage=%u attempts=%u reply=%u",
                                    s.txStatus, static_cast<UInt32>(s.stage), s.managementAttempts, reply);
                    if (!mlme || (!reply && s.managementAttempts >= 3)) {
                        s.error = "management-tx-failed";
                        s.cancelRequested = true;
                    } else if (!reply)
                        s.managementRetryMs = nowMs + 250;
                }
            } else if (!s.txManagement)
                ++s.txPackets;
            if (s.lastTxEAPOL)
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: [connection] eapol-tx-complete id=%u status=%u security=%u peers=%u\n", s.txId, s.txStatus, s.securityPhase, s.peerCount);
            if (s.lastTxSpectrum) {
                s.spectrum.inFlight = false;
                s.spectrum.length = 0;
                if (s.txStatus)
                    ++s.spectrum.dropped;
                else
                    ++s.spectrum.completed;
                s.txWakePending = true;
            }
            if (!s.txManagement && getOutputQueue())
                getOutputQueue()->service(1); // IOBasicOutputQueue::kServiceAsync, avoid recursive output
        } else if (nowMs - s.txSinceMs >= 5000)
            return "packet-completion-timeout";
    }
    if (s.txWakePending && !Ath10k::dataTXBlocked(s)) {
        s.txWakePending = false;
        if (getOutputQueue())
            getOutputQueue()->service(1);
    }
    if (s.stats.step) {
        const char *error = serviceStatsMaintenance(nowMs);
        if (error)
            return error;
        if (s.stats.step)
            return nullptr;
    }
    if (s.radio.step) {
        const char *error = serviceRadioMaintenance(nowMs);
        if (error)
            return error;
        if (s.radio.step || s.radio.blocked)
            return nullptr;
    }
    if (s.maintenance.step) {
        const char *error = serviceAPMaintenance(nowMs);
        if (error)
            return error;
        if (s.maintenance.step)
            return nullptr;
    }
    if (s.cancelRequested && !_wmiScan.completed)
        _wmiScan.cancelRequested = true;
    if (s.cancelRequested && s.wmiOwned) {
        Ath10k::CESnapshot snap {};
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex != s.wmiNext)
            return "cancel-ce-state";
        if (snap.currentSrcRead == s.wmiNext && !_wmi.credits.outstanding) {
            if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
                return "cancel-ce-sync";
            s.wmiOwned = false;
            if (s.stage == LinkStage::Up)
                s.vdevUp = true;
        } else
            return nowMs - s.sinceMs >= 5000 ? "cancel-ce-timeout" : nullptr;
    }
    if (s.cancelRequested && s.submitted && ((s.stage == LinkStage::Start && !s.startReply) || (s.stage == LinkStage::Peer && !s.peerMapped) || (s.stage == LinkStage::Barrier && !_connectionEcho.replyReceived))) {
        // The serial DMA command and its credit have been drained above. An
        // absent semantic reply is precisely why we are cancelling: requiring
        // that reply again prevented rollback from ever reaching DELETE/STOP.
        // Compensating commands and their replies/barrier remain mandatory.
        s.rollback.active = true;
        s.rollback.startPending = s.stage == LinkStage::Start;
        if (s.stage == LinkStage::Start)
            s.vdevStartIssued = true;
        if (s.stage == LinkStage::Peer)
            s.peerCreateIssued = true;
        if (s.stage == LinkStage::Barrier) {
            s.rollback.echoPending = true;
            s.rollback.echoCookie = _connectionEcho.cookie;
        }
        ++s.diagnostics.rollbacks;
        s.diagnostics.lastRollbackStage = static_cast<UInt32>(s.stage);
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] rollback stage=%u cmd=0x%x elapsed=%llu first-error=%s; CE3 drained, DELETE/STOP/ECHO required\n",
                          static_cast<UInt32>(s.stage), s.diagnostics.lastCommand, static_cast<unsigned long long>(nowMs - s.sinceMs), s.error);
        s.submitted = false;
    }
    if (s.cancelRequested && s.stage == LinkStage::Connected && s.secure && s.submitted && ((s.securityPhase <= 2 && !s.securityAck) || (s.securityPhase == 4 && !_connectionEcho.replyReceived)))
        return nowMs - s.sinceMs >= 5000 ? "cancel-security-response-timeout" : nullptr;
    if (s.cancelRequested && s.csa.submitted && ((s.csa.phase == Ath10k::ChannelSwitchPhase::Restart && !s.csa.restartReply) || (s.csa.phase == Ath10k::ChannelSwitchPhase::Barrier && !_connectionEcho.replyReceived)))
        return nowMs - s.csa.sinceMs >= 5000 ? "cancel-channel-switch-response-timeout" : nullptr;
    Ath10k::stationWatchdog(s, nowMs, !_wmiScan.completed);
    if (s.radio.step || s.radio.appliedPS || (s.stage == LinkStage::Connected && s.vdevUp && s.operatingChannel && s.disconnect == Ath10k::DisconnectStage::None)) {
        const char *error = serviceRadioMaintenance(nowMs);
        if (error)
            return error;
        if (s.radio.step || s.radio.blocked)
            return nullptr;
    }
    if (s.cancelRequested && s.stage <= LinkStage::Scan && !s.wmiOwned && !s.txOwned) {
        Ath10k::resetDisconnected(s);
        _controlOwner = nullptr;
        publishConnection();
        return nullptr;
    }
    if (s.cancelRequested && s.disconnect == Ath10k::DisconnectStage::None && !s.wmiOwned && !s.txOwned) {
        // Completed serial command/packet ownership is drained before teardown.
        s.cancelRequested = false;
        s.disconnect = Ath10k::DisconnectStage::Drain;
        s.sinceMs = nowMs;
        s.submitted = false;
        s.securityCommandInFlight = false;
        s.securityCommandPhase = 0;
        s.portAuthorized = false;
        networkLink(false);
        s.diagnostics.lastDisconnectReason = Ath10k::connectionHasError(s) ? s.error : "connection-cancelled";
        s.diagnostics.lastCancelOrigin = s.diagnostics.cancelOrigin;
        s.diagnostics.lastDisconnectStage = static_cast<UInt32>(s.stage);
        s.diagnostics.lastDisconnectSecurity = s.securityPhase;
        s.diagnostics.lastDisconnectPeers = s.peerCount;
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: [connection] disconnect-begin reason=%s stage=%u security=%u peers=%u\n",
                                 s.error, static_cast<UInt32>(s.stage), s.securityPhase, s.peerCount);
    }
    if (s.disconnect != Ath10k::DisconnectStage::None)
        return serviceDisconnect(nowMs);
    if (s.stage == LinkStage::Connected && s.csa.phase != Ath10k::ChannelSwitchPhase::Idle)
        return serviceChannelSwitch(nowMs);
    if (s.stage == LinkStage::Connected && s.probe.active && !s.cancelRequested) {
        if (s.txOwned || s.dataPending || s.wmiOwned || s.submitted || _wmi.credits.outstanding || !_wmiScan.completed || s.radio.appliedPS || s.radio.step || s.radio.blocked || s.radio.powerBlocked)
            return nullptr;
        if (nowMs >= s.probe.deadlineMs) {
            if (s.probe.attempts >= 3) {
                s.error = "ap-probe-timeout";
                s.cancelRequested = true;
                s.probe = {};
                return nullptr;
            }
            const bool mayInitiate = Ath10k::regulatoryPower(s.regulatory, s.operatingChannel, s.centerChannel, s.width) != 0 && Ath10k::countryPower(s.regulatory.country, s.operatingChannel, 20, s.regulatory.indoor, true, s.regulatory.stationDFS, true) != 0 && (!s.regulatory.boardCountry || Ath10k::countryPower(s.regulatory.boardCountry, s.operatingChannel, 20, s.regulatory.indoor, true, s.regulatory.stationDFS, true) != 0);
            if (mayInitiate) {
                UInt8 frame[128] {};
                const UInt32 n = Ath10k::buildAPProbe(frame, sizeof(frame), s);
                if (!n)
                    return "ap-probe-build";
                const char *error = submitNetworkPacket(frame, n, true, nowMs);
                if (error)
                    return error;
                s.lastTxProbe = true;
            }
            ++s.probe.attempts;
            s.probe.deadlineMs = nowMs + 1000;
        }
        return nullptr;
    }
    if (s.stage == LinkStage::Connected) {
        if (!s.secure || (s.portAuthorized && !s.rekeyKind)) {
            const char *error = serviceAPMaintenance(nowMs);
            if (error || s.maintenance.step || s.maintenance.blocked)
                return error;
            if (s.spectrum.pending) {
                auto &r = s.spectrum;
                if (!r.sinceMs)
                    r.sinceMs = nowMs ? nowMs : 1;
                if (nowMs >= r.sinceMs && nowMs - r.sinceMs >= 5000) {
                    r.pending = false;
                    r.length = 0;
                    ++r.dropped;
                    s.txWakePending = true;
                    return nullptr;
                }
                if (s.txOwned || s.dataPending || s.wmiOwned || s.submitted || s.eapolPause || s.txPauseMask || _wmi.credits.outstanding || !_wmiScan.completed || _wmiScan.txOwned || s.radio.appliedPS || s.radio.blocked || s.radio.powerBlocked)
                    return nullptr;
                Ath10k::htcWriteLE16(r.frame + 22, UInt16((s.sequence & 4095) << 4));
                if (r.frame[25] == 3 && r.length == 31)
                    r.frame[29] = s.radio.appliedPower / 2;
                r.pending = false;
                r.inFlight = true;
                error = submitNetworkPacket(r.frame, r.length, true, nowMs);
                if (error)
                    return error;
                ++s.sequence;
                return nullptr;
            }
            if (s.spectrum.inFlight)
                return nullptr;
            return serviceStatsMaintenance(nowMs);
        }
        if (nowMs - s.sinceMs >= 15000) {
            s.error = "wpa2-handshake-timeout";
            ATH10K_LOG_ERROR("conn", "wpa2-timeout elapsed-ms=%llu phase=%u eapol=%u tx-eapol=%u tx-failed=%u authorize=%u",
                             static_cast<unsigned long long>(nowMs - s.sinceMs), s.securityPhase, s.eapolCount,
                             s.lastTxEAPOL, s.eapolTxFailed, s.authorizeRequested);
            s.cancelRequested = true;
            return nullptr;
        }
        if (!s.securityPhase || s.securityPhase >= 5 || (s.securityPhase == 3 && !s.authorizeRequested))
            return nullptr;
        if (!s.submitted) {
            if (s.txOwned || s.wmiOwned || s.dataPending || !_wmiScan.completed || _wmiScan.txOwned || _wmi.credits.outstanding)
                return nullptr;
            if (s.securityPhase <= 2 && s.securityCommandInFlight)
                return "security-command-overlap";
            UInt32 bytes = Ath10k::buildSecurityWMI(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
            if (!bytes)
                return "security-command-build";
            if (s.securityPhase == 4) {
                _connectionEcho = {};
                _connectionEcho.cookie = 0xa7100057;
                _connectionEcho.submitted = true;
            }
            s.submitted = true;
            s.securityAck = false;
            if (s.securityPhase <= 2) {
                s.securityCommandPhase = static_cast<UInt8>(s.securityPhase);
                s.securityCommandInFlight = true;
            }
            const bool keyInstall = s.securityPhase <= 2;
            auto &securityTrace = s.securityCommandDiagnostics;
            if (keyInstall) {
                ++securityTrace.attempts;
                securityTrace.phase = static_cast<UInt8>(s.securityPhase);
                securityTrace.peer = s.peerId;
                securityTrace.cipher = s.securityPhase == 2 ? s.groupCipher : AthSecurity::cipherCCMP;
                securityTrace.securityGeneration = s.securityGeneration;
                securityTrace.rxKeyEpoch = s.rxKeyEpoch;
                securityTrace.peerIdentityGeneration = s.peerIdentityGeneration;
                securityTrace.lastAttemptNS = Ath10k::uptimeNS();
                if (s.securityPhase == 1) {
                    securityTrace.lastPhase4EchoNS = 0;
                    securityTrace.phase4EchoLatencyNS = 0;
                }
                securityTrace.lastResult = "submit-attempt";
            }
            const char *error = submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext);
            if (error) {
                if (keyInstall)
                    securityTrace.lastResult = "submit-error";
                s.securityCommandInFlight = false;
                s.securityCommandPhase = 0;
                return error;
            }
            if (s.securityPhase == 4)
                _connectionEcho.startedNS = Ath10k::uptimeNS();
            if (keyInstall) {
                ++s.securityCommandSerial;
                if (!s.securityCommandSerial)
                    ++s.securityCommandSerial;
                ++securityTrace.submitted;
                securityTrace.serial = s.securityCommandSerial;
                securityTrace.lastSubmitNS = Ath10k::uptimeNS();
                securityTrace.lastCE3CompleteNS = 0;
                securityTrace.lastSECIndicationNS = 0;
                securityTrace.lastAcceptedSECIndicationNS = 0;
                securityTrace.submitToCE3NS = 0;
                securityTrace.submitToSECIndNS = 0;
                securityTrace.ce3ToSECIndNS = 0;
                securityTrace.lastCE3BeforeSECIndication = false;
                securityTrace.lastResult = "submitted";
            }
            ++s.wmiSequence;
            return nullptr;
        }
        if (s.wmiOwned) {
            Ath10k::CESnapshot snapshot {};
            if (!Ath10k::readCESnapshot(_regs, 3, snapshot) || !validateBMIPipeStructure(3, snapshot) || snapshot.srcWriteIndex != s.wmiNext)
                return "security-ce-state";
            if (snapshot.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
                return nullptr;
            if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
                return "security-ce-sync";
            s.wmiOwned = false;
            if (s.securityPhase <= 2)
                Ath10k::recordSecurityCommandCE3Completion(s, Ath10k::uptimeNS());
            AthSecurity::wipe(_connectionCommand.virtualAddress(), 256);
        }
        if (s.securityPhase <= 2) {
            if (!s.securityCommandInFlight || s.securityCommandPhase != s.securityPhase)
                return "security-command-state";
            if (!s.securityAck)
                return nullptr;
            // Both independent conditions are now satisfied: CE3 ownership was
            // returned above and the matching local phase observed SEC_IND.
            // This is not a firmware correlation token; same-phase stale SEC_IND
            // remains indistinguishable without a protocol field or barrier.
            s.securityCommandInFlight = false;
            s.securityCommandPhase = 0;
        }
        if (s.securityPhase == 4 && (!_connectionEcho.replyReceived || (s.rekeyKind && _rxSetup.pendingMPDUs)))
            return nullptr;
        if (s.securityPhase == 1) {
            bcopy(s.temporalKey, s.installedPair, 16);
            s.pairInstalled = true;
        }
        if (s.securityPhase == 2) {
            bcopy(s.groupKey, s.installedGroups[s.groupIndex], 32);
            s.groupInstalled[s.groupIndex] = true;
        }
        if (s.securityPhase == 1 && s.rekeySkipGroup)
            s.securityPhase = 2;
        if (s.securityPhase == 2) {
            AthSecurity::wipe(s.temporalKey, 16);
            AthSecurity::wipe(s.groupKey, 32);
        }
        ++s.securityPhase;
        s.submitted = false;
        if (s.rekeyKind && s.securityPhase == 3)
            s.securityPhase = 4;
        if (s.securityPhase == 5) {
            if (s.rekeyKind) {
                flushNetworkRX();
                _rxReorder.discardForKeyChange([](Ath10k::RXReorderEntry *entry, UInt32 bytes) { IOFree(entry, bytes); });
                _rxDefrag.reset();
                _rxBatch.wipe();
                if (s.rekeyKind == 2) {
                    bzero(s.pairPN, sizeof(s.pairPN));
                    bzero(s.pairSeqValid, sizeof(s.pairSeqValid));
                }
                if (!s.rekeySkipGroup) {
                    UInt64 pn = 0;
                    for (unsigned i = 0; i < 6; ++i)
                        pn |= UInt64(s.groupRSC[i]) << (8 * i);
                    for (auto &v : s.groupPN)
                        v = pn;
                    bzero(s.groupSeqValid, sizeof(s.groupSeqValid));
                }
                s.rekeyKind = 0;
                s.rekeySkipGroup = false;
            }
            ++s.securityGeneration;
            ++s.rxKeyEpoch;
            s.portAuthorized = true;
            networkLink(true);
            ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: [connection] port-authorized generation=%u peer=%u peers=%u channel=%u ap-step=%u\n",
                                     s.securityGeneration, s.peerId, s.peerCount, s.operatingChannel, s.maintenance.step);
            if (getOutputQueue())
                getOutputQueue()->service(1);
        }
        publishConnection();
        return nullptr;
    }
    if (s.stage == LinkStage::Scan) {
        if (!_wmiScan.completed || !networkEnabled())
            return nullptr;
        if (_rxSetup.major != 3 || (_wmi.serviceBitmap[76 / 4] & (1u << (76 % 4))))
            return "management-tx-abi-not-supported";
        s.firmwareHT = _wmi.htCapability;
        s.firmwareVHT = _wmi.vhtCapability;
        s.rfChains = static_cast<UInt8>(_wmiInit.requestedChainMask == 1 ? 1 : 2);
        s.regulatory = _regulatory;
        const char *error = Ath10k::selectOpenBSS(s, _wmiBSS);
        if (error)
            return error;
        s.stage = LinkStage::Start;
        s.sinceMs = nowMs;
        if (!_connectionCommand.allocated() && !_connectionCommand.allocate(256, 128, _dmaMapper))
            return "connection-command-allocation";
    }
    // 只有命令真正发出子之后才按 5 s 计时；还没提交（在等 CE、信用或 TX
    // pause）时用更长的上界，避免把排队时间误判成阶段超时。
    const UInt64 timeoutBase = (s.submitted && s.stageSubmitMs) ? s.stageSubmitMs : s.sinceMs;
    const UInt64 timeoutWindow = s.submitted ? 5000 : 15000;
    if (nowMs >= timeoutBase && nowMs - timeoutBase >= timeoutWindow && !s.wmiOwned && !s.txOwned) {
        Ath10k::connectionFailure(s, "connection-stage-timeout");
        s.cancelRequested = true;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] timeout stage=%u cmd=0x%x start-reply=%u peer-mapped=%u echo-reply=%u peers=%u\n",
                          static_cast<UInt32>(s.stage), s.diagnostics.lastCommand, s.startReply, s.peerMapped, _connectionEcho.replyReceived, s.peerCount);
        return nullptr;
    }
    const bool management = s.stage == LinkStage::Auth || s.stage == LinkStage::Assoc;
    if (management && s.submitted && !s.txOwned && s.txComplete && !(s.stage == LinkStage::Auth ? s.authReply : s.assocReply) && nowMs >= s.managementRetryMs) {
        if (s.managementAttempts >= 3) {
            s.error = "management-response-timeout";
            s.cancelRequested = true;
            return nullptr;
        }
        s.submitted = false;
    }
    if (!s.submitted) {
        if (s.txOwned || s.wmiOwned)
            return nullptr;
        if (management) {
            if (s.txPauseMask)
                return nullptr;
            UInt8 frame[256];
            UInt32 length = Ath10k::buildStationManagement(frame, sizeof(frame), s);
            if (!length)
                return "management-build";
            s.submitted = true;
            s.stageSubmitMs = nowMs;
            const char *error = submitNetworkPacket(frame, length, true, nowMs);
            if (error)
                return error;
            ++s.managementAttempts;
            s.managementRetryMs = nowMs + 1000;
            ++s.sequence;
        } else {
            UInt32 bytes = Ath10k::buildConnectionWMI(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
            if (!bytes)
                return "connection-command-build";
            if (s.stage == LinkStage::Start) {
                s.radio.targetDTIM = s.ap.timPresent ? s.ap.dtimPeriod : 0;
                s.radio.targetBeacon = s.ap.beaconInterval;
            }
            if (s.stage == LinkStage::Barrier) {
                _connectionEcho = {};
                _connectionEcho.cookie = 0xa7100047;
                _connectionEcho.submitted = true;
            }
            if (s.stage == LinkStage::Start)
                s.vdevStartIssued = true;
            if (s.stage == LinkStage::Peer)
                s.peerCreateIssued = true;
            s.submitted = true;
            s.stageSubmitMs = nowMs;
            const char *error = submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext);
            if (error)
                return error;
            ++s.wmiSequence;
        }
        return nullptr;
    }
    if (s.wmiOwned) {
        Ath10k::CESnapshot snapshot {};
        if (!Ath10k::readCESnapshot(_regs, 3, snapshot) || !validateBMIPipeStructure(3, snapshot) || snapshot.srcWriteIndex != s.wmiNext)
            return "connection-wmi-state";
        if (snapshot.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
            return nullptr;
        if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
            return "connection-wmi-completion-sync";
        s.wmiOwned = false;
        if (s.stage == LinkStage::Up)
            s.vdevUp = true;
    }
    if (s.stage == LinkStage::PeerAssoc && s.ap.wmmPresent && !s.wmmConfigured) {
        s.wmmConfigured = true;
        s.submitted = false;
        s.sinceMs = nowMs;
        return nullptr;
    }
    if (management && (s.txOwned || !s.txComplete))
        return nullptr;
    if (s.stage == LinkStage::Start && !s.startReply)
        return nullptr;
    if (s.stage == LinkStage::Start) {
        s.radio.appliedDTIM = s.radio.targetDTIM;
        s.radio.appliedBeacon = s.radio.targetBeacon;
    }
    if (s.stage == LinkStage::Peer && !s.peerMapped)
        return nullptr;
    if (s.stage == LinkStage::Auth && !s.authReply)
        return nullptr;
    if (s.stage == LinkStage::Assoc && !s.assocReply)
        return nullptr;
    if (s.stage == LinkStage::Barrier && !_connectionEcho.replyReceived)
        return nullptr;
    s.stage = static_cast<LinkStage>(static_cast<UInt32>(s.stage) + 1);
    s.submitted = false;
    s.sinceMs = nowMs;
    s.managementAttempts = 0;
    s.managementRetryMs = 0;
    if (s.stage == LinkStage::Connected) {
        s.lastBeaconMs = nowMs;
        s.radio.appliedPower = s.radio.vdevPower = s.txPowerHalfDbm;
        s.maintenance.blocked = true;
        s.portAuthorized = !s.secure;
        networkLink(!s.secure);
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: [connection] association-complete aid=%u peer=%u; controlled port follows security state\n", s.aid, s.peerId);
    }
    publishConnection();
    return nullptr;
}

const char *Ath10kPCIDevice::serviceAPMaintenance(UInt64 nowMs)
{
    auto &s = _connection;
    auto &m = s.maintenance;
    if (!m.step) {
        if (s.cancelRequested || s.disconnect != Ath10k::DisconnectStage::None) {
            m.blocked = false;
            m.draining = false;
            m.sinceMs = 0;
            return nullptr;
        }
        if (s.stats.step || s.submitted || s.radio.step || s.radio.blocked || s.radio.powerBlocked || s.rekeyKind || s.eapolPause || s.csa.phase != Ath10k::ChannelSwitchPhase::Idle || s.probe.active || !s.portAuthorized || !_wmiScan.completed) {
            m.draining = false;
            m.sinceMs = 0;
            return nullptr;
        }
        const auto desired = Ath10k::desiredAPConfig(s);
        if (m.valid && Ath10k::sameAPConfig(desired, m.applied)) {
            // An AP can revert a beacon parameter while we are draining TX.
            // Disarm the abandoned transaction, including its old deadline.
            if (m.blocked)
                s.txWakePending = true;
            m.blocked = false;
            m.draining = false;
            m.sinceMs = 0;
            return nullptr;
        }
        if (!m.draining) {
            m.draining = true;
            m.blocked = true;
            m.sinceMs = nowMs;
        }
        if (nowMs - m.sinceMs >= 5000)
            return "ap-maintenance-drain-timeout";
        if (s.wmiOwned || s.txOwned || s.dataPending || !_wmiScan.completed || _wmiScan.txOwned || _wmi.credits.outstanding)
            return nullptr;
        m.target = desired;
        m.ratesPending = s.htEnabled && (!m.peerRatesValid || m.peerNSS != desired.nss || m.peerWidth != desired.width);
        ++m.generation;
        m.step = 1;
        m.submitted = false;
        m.sinceMs = nowMs;
    }
    if (nowMs - m.sinceMs >= 5000)
        return "ap-maintenance-timeout";
    if (!m.submitted) {
        // Skip unchanged fields, retaining the complete transaction through ECHO.
        while (m.step < 8) {
            bool skip = false;
            const auto &a = m.applied;
            const auto &t = m.target;
            if (m.step == 1) {
                skip = !t.wmmPresent;
                if (m.valid) {
                    skip = true;
                    for (UInt32 i = 0; i < 16; ++i)
                        if (a.wmm[i] != t.wmm[i])
                            skip = false;
                    if (a.wmmPresent != t.wmmPresent || a.wmmCount != t.wmmCount)
                        skip = false;
                    if (!t.wmmPresent)
                        skip = true;
                }
            } else if (m.step == 2)
                skip = m.valid && a.slot == t.slot;
            else if (m.step == 3)
                skip = m.valid && a.preamble == t.preamble;
            else if (m.step == 4 || m.step == 5)
                skip = m.valid && a.protection == t.protection;
            else if (m.step == 6)
                skip = !s.htEnabled || (m.valid && a.smps == t.smps);
            else if (m.step == 7)
                skip = !s.htEnabled || (m.valid && a.nss == t.nss);
            if (!skip)
                break;
            ++m.step;
        }
        if (m.step == 8 && m.ratesPending)
            m.step = 9;
        if (s.wmiOwned || _wmi.credits.outstanding)
            return nullptr;
        const UInt32 n = Ath10k::buildAPMaintenance(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
        if (!n)
            return "ap-maintenance-build";
        if (m.step == 8) {
            _connectionEcho = {};
            _connectionEcho.cookie = Ath10k::apMaintenanceCookie(s);
            _connectionEcho.submitted = true;
        }
        m.submitted = true;
        m.sinceMs = nowMs;
        const char *error = submitNetworkCE(3, _connectionCommand, n, s.wmiNext);
        if (error)
            return error;
        ++s.wmiSequence;
        return nullptr;
    }
    if (s.wmiOwned) {
        Ath10k::CESnapshot snap {};
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex != s.wmiNext)
            return "ap-maintenance-ce-state";
        if (snap.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
            return nullptr;
        if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
            return "ap-maintenance-ce-sync";
        s.wmiOwned = false;
    }
    if (m.step == 8) {
        if (!_connectionEcho.replyReceived || _connectionEcho.cookie != Ath10k::apMaintenanceCookie(s))
            return nullptr;
        m.applied = m.target;
        m.valid = true;
        Ath10k::applyPeerRates(s, m.target.nss, m.target.width);
        m.peerRatesValid = true;
        m.peerNSS = m.target.nss;
        m.peerWidth = m.target.width;
        ++m.completed;
        m.step = 0;
        m.submitted = false;
        m.blocked = !Ath10k::sameAPConfig(Ath10k::desiredAPConfig(s), m.applied);
        m.draining = false;
        m.sinceMs = nowMs;
        if (!m.blocked && !s.cancelRequested && !s.csa.blocked && !s.radio.blocked && !s.radio.powerBlocked && !s.eapolPause && getOutputQueue())
            getOutputQueue()->service(1);
        publishConnection();
        return nullptr;
    }
    if (m.step == 11) {
        m.ratesPending = false;
        m.step = 8;
    } else
        ++m.step;
    m.submitted = false;
    m.sinceMs = nowMs;
    return nullptr;
}

const char *Ath10kPCIDevice::serviceStatsMaintenance(UInt64 nowMs)
{
    auto &s = _connection;
    auto &m = s.stats;
    if (!m.step) {
        if (!m.nextMs) {
            m.nextMs = nowMs + 10000;
            return nullptr;
        }
        if (nowMs < m.nextMs || s.stage != Ath10k::LinkStage::Connected || !s.portAuthorized || s.cancelRequested || s.disconnect != Ath10k::DisconnectStage::None || s.submitted || s.rekeyKind || s.eapolPause || s.radio.step || s.radio.blocked || s.radio.powerBlocked || s.maintenance.step || s.maintenance.blocked || s.probe.active || s.csa.phase != Ath10k::ChannelSwitchPhase::Idle || s.wmiOwned || !_wmiScan.completed || _wmiScan.txOwned || _wmi.credits.outstanding)
            return nullptr;
        m.step = 1;
        m.submitted = false;
        ++m.generation;
        m.sinceMs = nowMs;
    }
    if (nowMs >= m.sinceMs && nowMs - m.sinceMs >= Ath10k::kStatsMaintenanceHostMs) {
        auto &d = s.diagnostics;
        ++d.statsTimeouts;
        d.statsTimeoutStep = m.step;
        d.statsTimeoutWmiOwned = s.wmiOwned;
        d.statsTimeoutCredits = _wmi.credits.outstanding;
        ATH10K_LOG_WARN_RL("conn", 32, "stats-timeout step=%u wmi-owned=%u credits=%u submitted=%u",
                           m.step, s.wmiOwned, _wmi.credits.outstanding, m.submitted);
        // Once CE3 and the WMI credit are returned, only the optional ECHO
        // reply is missing. Abandoning that informational query is safe and
        // must not reset the whole firmware runtime.
        if (!s.wmiOwned && !_wmi.credits.outstanding) {
            ++d.statsAbandoned;
            _connectionEcho = {};
            m.step = 0;
            m.submitted = false;
            m.nextMs = nowMs + 10000;
            publishConnection();
            return nullptr;
        }
        return "stats-maintenance-timeout";
    }
    if (!m.submitted) {
        if (s.wmiOwned || _wmi.credits.outstanding)
            return nullptr;
        const UInt32 n = Ath10k::buildStatsRequest(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
        if (!n)
            return "stats-maintenance-build";
        if (m.step == 2) {
            _connectionEcho = {};
            _connectionEcho.cookie = Ath10k::statsCookie(s);
            _connectionEcho.submitted = true;
        }
        m.submitted = true;
        m.sinceMs = nowMs;
        const char *error = submitNetworkCE(3, _connectionCommand, n, s.wmiNext);
        if (error)
            return error;
        ++s.wmiSequence;
        return nullptr;
    }
    if (s.wmiOwned) {
        Ath10k::CESnapshot snap {};
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex != s.wmiNext)
            return "stats-maintenance-ce-state";
        if (snap.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
            return nullptr;
        if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
            return "stats-maintenance-ce-sync";
        s.wmiOwned = false;
    }
    if (m.step == 1) {
        m.step = 2;
        m.submitted = false;
        m.sinceMs = nowMs;
        return nullptr;
    }
    if (!_connectionEcho.replyReceived || _connectionEcho.cookie != Ath10k::statsCookie(s))
        return nullptr;
    // Statistics may be absent or have an unsupported layout. Only the WMI
    // credit/CE/ECHO barrier confirms ownership; a stats event never does.
    m.step = 0;
    m.submitted = false;
    ++m.completed;
    m.nextMs = nowMs + 10000;
    publishConnection();
    return nullptr;
}

const char *Ath10kPCIDevice::serviceRadioMaintenance(UInt64 nowMs)
{
    auto &s = _connection;
    auto &r = s.radio;
    if (!r.step) {
        // Own the complete WMI transaction, including the period after CE completion.
        if (s.submitted || s.stats.step || s.maintenance.step || s.csa.submitted || s.csa.phase > Ath10k::ChannelSwitchPhase::Drain || s.disconnect > Ath10k::DisconnectStage::Drain) {
            r.blocked = false;
            return nullptr;
        }
        bool desired = r.requestedPS && s.disconnect == Ath10k::DisconnectStage::None && s.ap.timPresent && s.portAuthorized && !s.cancelRequested && !s.rekeyKind && !s.eapolPause && !s.probe.active && !s.spectrum.pending && !s.spectrum.inFlight && s.csa.phase == Ath10k::ChannelSwitchPhase::Idle && _wmiScan.completed;
        UInt8 power = Ath10k::stationOperationalPowerLimit(s);
        if (!power) {
            ATH10K_LOG_ERROR("power", "tx-forbidden channel=%u width=%u tx-power=%u applied=%u constraint=%u",
                             s.operatingChannel, s.width, s.txPowerHalfDbm, r.appliedPower, s.powerConstraintDb);
            s.error = "ap-power-constraint-forbids-tx";
            s.cancelRequested = true;
            r.powerBlocked = true;
            desired = false;
            if (!r.appliedPS) {
                r.blocked = false;
                return nullptr;
            }
            power = r.appliedPower;
        }
        const bool timing = !s.cancelRequested && s.ap.timPresent && (r.appliedDTIM != s.ap.dtimPeriod || r.appliedBeacon != s.ap.beaconInterval);
        if (desired == r.appliedPS && power == r.appliedPower && !timing) {
            if (r.blocked) {
                s.txWakePending = true;
            }
            r.blocked = false;
            if (!s.cancelRequested) {
                r.powerBlocked = false;
            }
            return nullptr;
        }
        if (!r.blocked) {
            r.blocked = true;
            r.sinceMs = nowMs;
        }
        if (nowMs - r.sinceMs >= 5000)
            return "radio-maintenance-drain-timeout";
        if (s.wmiOwned || s.txOwned || s.dataPending || _wmi.credits.outstanding || _wmiScan.txOwned)
            return nullptr;
        r.targetPS = desired;
        r.targetPower = power;
        r.targetDTIM = s.ap.dtimPeriod;
        r.targetBeacon = s.ap.beaconInterval;
        r.submitted = false;
        r.step = timing ? (r.appliedPS ? 10 : 9) : (desired && !r.configuredPS ? 1 : 6);
        ++r.generation;
        r.sinceMs = nowMs;
    }
    if (nowMs - r.sinceMs >= 5000)
        return "radio-maintenance-timeout";
    if (!r.submitted) {
        if (s.wmiOwned || _wmi.credits.outstanding)
            return nullptr;
        const UInt32 n = Ath10k::buildRadioMaintenance(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
        if (!n)
            return "radio-maintenance-build";
        if (r.step == 8) {
            _connectionEcho = {};
            _connectionEcho.cookie = Ath10k::radioCookie(s);
            _connectionEcho.submitted = true;
        }
        r.submitted = true;
        r.sinceMs = nowMs;
        const char *error = submitNetworkCE(3, _connectionCommand, n, s.wmiNext);
        if (error)
            return error;
        ++s.wmiSequence;
        return nullptr;
    }
    if (s.wmiOwned) {
        Ath10k::CESnapshot snap {};
        if (!Ath10k::readCESnapshot(_regs, 3, snap) || !validateBMIPipeStructure(3, snap) || snap.srcWriteIndex != s.wmiNext)
            return "radio-maintenance-ce-state";
        if (snap.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
            return nullptr;
        if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
            return "radio-maintenance-ce-sync";
        s.wmiOwned = false;
    }
    if (r.step == 8) {
        if (!_connectionEcho.replyReceived || _connectionEcho.cookie != Ath10k::radioCookie(s))
            return nullptr;
        r.appliedPS = r.targetPS;
        r.configuredPS = r.configuredPS || r.targetPS;
        r.appliedPower = r.targetPower;
        r.appliedDTIM = r.targetDTIM;
        r.appliedBeacon = r.targetBeacon;
        s.txPowerHalfDbm = r.targetPower;
        r.step = 0;
        r.submitted = false;
        ++r.completed;
        s.lastBeaconMs = nowMs;
        r.powerBlocked = !Ath10k::stationOperationalPowerLimit(s) || Ath10k::stationOperationalPowerLimit(s) < r.appliedPower;
        const bool stale = Ath10k::stationOperationalPowerLimit(s) != r.targetPower || (s.ap.timPresent && (s.ap.dtimPeriod != r.targetDTIM || s.ap.beaconInterval != r.targetBeacon));
        r.blocked = stale;
        r.sinceMs = nowMs;
        if (!r.blocked && !r.powerBlocked && !s.csa.blocked && !s.probe.active && !s.eapolPause && !s.cancelRequested && getOutputQueue())
            getOutputQueue()->service(1);
        publishConnection();
        return nullptr;
    }
    if (r.step == 10) {
        r.appliedPS = false;
        r.step = 9;
    } else if (r.step == 9)
        r.step = 11;
    else if (r.step == 11) {
        r.configuredPS = false;
        r.step = r.targetPS ? 1 : 6;
    } else if (r.step == 6 && !Ath10k::stationOperationalPowerLimit(s))
        r.step = 8;
    else
        ++r.step;
    r.submitted = false;
    r.sinceMs = nowMs;
    return nullptr;
}

const char *Ath10kPCIDevice::serviceChannelSwitch(UInt64 nowMs)
{
    using P = Ath10k::ChannelSwitchPhase;
    auto &s = _connection;
    auto &c = s.csa;
    auto abort = [&](const char *reason) -> const char * {
        ATH10K_LOG_ERROR("csa","abort reason=%s phase=%u target=%u/%u width=%u count=%u",
            reason,static_cast<UInt32>(c.phase),c.primary,c.center,c.width,c.count);
        c.status=reason;c.blocked=true;s.error=reason;
        s.cancelRequested=true;c.phase=P::Idle;publishConnection();return nullptr; };
    if (c.phase == P::Announced) {
        if (!_wmiScan.completed)
            _wmiScan.cancelRequested = true;
        if (!c.dueMs || c.armedGeneration != c.generation || c.count < c.armedCount) {
            UInt64 interval = s.ap.beaconInterval ? UInt64(s.ap.beaconInterval) * 1024 / 1000 : 100;
            const UInt64 delay = UInt64(c.count) * interval;
            if (delay > 30000)
                return abort("channel-switch-countdown-too-long");
            const UInt64 due = nowMs + delay;
            if (!c.dueMs || due < c.dueMs)
                c.dueMs = due;
            c.armedCount = c.count;
            c.armedGeneration = c.generation;
        }
        // Stop submitting ahead of the deadline so outstanding DMA can drain.
        if (c.mode || c.dueMs <= nowMs + 100)
            c.blocked = true;
        if (nowMs < c.dueMs)
            return nullptr;
        c.blocked = true;
        c.phase = P::Drain;
        c.sinceMs = nowMs;
        c.status = "draining";
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: [connection] channel-switch-drain old=%u new=%u center=%u width=%u mode=%u\n", s.operatingChannel, c.primary, c.center, c.width, c.mode);
    }
    if (nowMs - c.sinceMs >= 5000) {
        // Unknown DMA ownership is escalated to the existing quiesce path.
        if (s.wmiOwned)
            return "channel-switch-command-timeout";
        return abort("channel-switch-timeout");
    }
    if (c.phase == P::Drain) {
        if (!_wmiScan.completed) {
            _wmiScan.cancelRequested = true;
            return nullptr;
        }
        if (_wmiScan.txOwned || s.txOwned || s.dataPending || s.wmiOwned || _wmi.credits.outstanding || s.rekeyKind)
            return nullptr;
        c.phase = P::Down;
        c.submitted = false;
        c.sinceMs = nowMs;
    }
    if (c.phase == P::Confirm) {
        if (!c.confirmed)
            return nullptr;
        ++c.completed;
        c.phase = P::Idle;
        c.blocked = false;
        c.status = "complete";
        s.lastBeaconMs = nowMs;
        if (!s.radio.powerBlocked && getOutputQueue())
            getOutputQueue()->service(1);
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: [connection] channel-switch-complete channel=%u center=%u width=%u; keys/replay state retained\n", s.operatingChannel, s.centerChannel, s.width);
        publishConnection();
        return nullptr;
    }
    if (!c.submitted) {
        if (s.wmiOwned || _wmi.credits.outstanding)
            return nullptr;
        if (c.phase == P::Restart) {
            s.radio.targetDTIM = s.ap.timPresent ? s.ap.dtimPeriod : 0;
            s.radio.targetBeacon = s.ap.beaconInterval;
            const UInt8 limit = Ath10k::stationPowerLimitFor(s, c.primary, c.center, c.width, c.countryPresent ? c.country : nullptr, c.countryLength);
            if (!limit)
                return abort("channel-switch-power-constraint-forbids-tx");
            if (limit < c.power)
                c.power = limit;
        }
        UInt32 bytes = Ath10k::buildChannelSwitchWMI(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
        if (!bytes)
            return abort("channel-switch-build");
        if (c.phase == P::Barrier) {
            _connectionEcho = {};
            _connectionEcho.cookie = Ath10k::channelSwitchCookie(s);
            _connectionEcho.submitted = true;
        }
        c.submitted = true;
        c.sinceMs = nowMs;
        s.sinceMs = nowMs;
        const char *error = submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext);
        if (error)
            return error;
        ++s.wmiSequence;
        publishConnection();
        return nullptr;
    }
    if (s.wmiOwned) {
        Ath10k::CESnapshot snapshot {};
        if (!Ath10k::readCESnapshot(_regs, 3, snapshot) || !validateBMIPipeStructure(3, snapshot) || snapshot.srcWriteIndex != s.wmiNext)
            return "channel-switch-ce-state";
        if (snapshot.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
            return nullptr;
        if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
            return "channel-switch-ce-sync";
        s.wmiOwned = false;
    }
    if (c.phase == P::Restart) {
        if (!c.restartReply)
            return nullptr;
        if (c.failed)
            return abort("vdev-restart-rejected");
        const UInt8 oldWidth = s.width, oldPeerWidth = Ath10k::peerBandwidth(s), oldNSS = s.nss;
        s.operatingChannel = c.primary;
        s.centerChannel = c.center;
        s.txPowerHalfDbm = c.power;
        s.width = c.width;
        if (c.countryPresent) {
            s.ap.countryPresent = true;
            s.ap.countryLength = c.countryLength;
            for (UInt32 i = 0; i < c.countryLength; ++i)
                s.ap.country[i] = c.country[i];
        }
        s.radio.appliedDTIM = s.radio.targetDTIM;
        s.radio.appliedBeacon = s.radio.targetBeacon;
        s.radio.vdevPower = s.radio.appliedPower = c.power;
        s.radio.powerBlocked = Ath10k::stationOperationalPowerLimit(s) < c.power;
        s.ap.rxChannel = s.ap.advertisedChannel = c.primary;
        s.ap.htOp[0] = c.primary;
        if (s.htEnabled) {
            s.ap.htOp[1] = (s.ap.htOp[1] & ~7u) | (s.width >= 40 ? (4 | (s.centerChannel > s.operatingChannel ? 1 : 3)) : 0);
            s.shortGI = (s.peerHT & s.localHT & (s.width >= 40 ? 0x40 : 0x20)) != 0;
        }
        if (s.vhtEnabled) {
            s.ap.vhtOp[0] = s.width == 80 ? 1 : 0;
            s.ap.vhtOp[1] = s.width == 80 ? c.center : 0;
            s.ap.vhtOp[2] = 0;
        }
        const auto desired = Ath10k::desiredAPConfig(s);
        Ath10k::applyPeerRates(s, desired.nss, desired.width);
        s.maintenance.blocked = true;
        if (oldWidth == s.width && oldPeerWidth == desired.width && oldNSS == desired.nss) {
            c.phase = P::Up;
            c.submitted = false;
            c.sinceMs = nowMs;
            publishConnection();
            return nullptr;
        }
    }
    if (c.phase == P::Down)
        s.vdevUp = false;
    if (c.phase == P::Up)
        s.vdevUp = true;
    if (c.phase == P::Barrier && (!_connectionEcho.replyReceived || _connectionEcho.cookie != Ath10k::channelSwitchCookie(s)))
        return nullptr;
    c.phase = static_cast<P>(static_cast<UInt32>(c.phase) + 1);
    c.submitted = false;
    c.sinceMs = nowMs;
    publishConnection();
    return nullptr;
}

const char *Ath10kPCIDevice::serviceDisconnect(UInt64 nowMs)
{
    using Ath10k::DisconnectStage;
    auto &s = _connection;
    if (nowMs - s.sinceMs >= 5000)
        return "disconnect-stage-timeout";
    if (s.disconnect == DisconnectStage::Drain) {
        if (!_wmiScan.completed) {
            _wmiScan.cancelRequested = true;
            return nullptr;
        }
        if (s.txOwned || s.dataPending || s.wmiOwned || _wmi.credits.outstanding)
            return nullptr;
        const bool started = s.vdevStarted || (s.vdevStartIssued && !s.startReply) || (s.stage >= Ath10k::LinkStage::Peer && s.stage < Ath10k::LinkStage::Failed);
        s.disconnect = started ? (s.vdevUp || (s.stage >= Ath10k::LinkStage::Barrier && s.stage < Ath10k::LinkStage::Failed) ? DisconnectStage::Down : DisconnectStage::ClearPair) : (s.peerCreateIssued ? DisconnectStage::DeletePeer : DisconnectStage::Barrier);
        s.sinceMs = nowMs;
    }
    if (!s.submitted) {
        // Linux DISABLE_KEY is a no-op if the peer already disappeared. Do not
        // issue a new key command to an absent peer; STOP/ECHO and RX/DMA
        // ownership still have to complete before wiping the association.
        if (!s.peerCount && (s.disconnect == DisconnectStage::ClearPair || s.disconnect == DisconnectStage::ClearGroup))
            s.disconnect = s.peerCreateIssued ? DisconnectStage::DeletePeer : DisconnectStage::Stop;
        while ((s.disconnect == DisconnectStage::ClearPair && !s.pairInstalled && s.securityPhase < 2) || (s.disconnect == DisconnectStage::ClearGroup && !s.groupInstalled[s.groupIndex] && s.securityPhase < 3) || (s.disconnect == DisconnectStage::DeletePeer && !s.peerCount && !s.peerCreateIssued) || (s.disconnect == DisconnectStage::Stop && !s.vdevStarted && !(s.vdevStartIssued && !s.startReply) && !(s.stage >= Ath10k::LinkStage::Peer && s.stage < Ath10k::LinkStage::Failed)))
            s.disconnect = static_cast<DisconnectStage>(static_cast<UInt32>(s.disconnect) + 1);
        UInt32 bytes = Ath10k::buildDisconnectWMI(static_cast<UInt8 *>(_connectionCommand.virtualAddress()), 256, _htcWMIControl.endpoint, s);
        if (!bytes)
            return "disconnect-command-build";
        if (s.disconnect == DisconnectStage::Barrier) {
            _connectionEcho = {};
            _connectionEcho.cookie = 0xa7590000u | ((s.disconnectCount + 1) & 0xffff);
            _connectionEcho.submitted = true;
        }
        if (s.disconnect == DisconnectStage::DeletePeer)
            s.deleteReply = false;
        if (s.disconnect == DisconnectStage::Stop)
            s.stopReply = false;
        s.securityAck = false;
        s.submitted = true;
        const char *error = submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext);
        if (error)
            return error;
        ++s.wmiSequence;
        publishConnection();
        return nullptr;
    }
    if (s.wmiOwned) {
        Ath10k::CESnapshot snapshot {};
        if (!Ath10k::readCESnapshot(_regs, 3, snapshot) || !validateBMIPipeStructure(3, snapshot) || snapshot.srcWriteIndex != s.wmiNext)
            return "disconnect-ce-state";
        if (snapshot.currentSrcRead != s.wmiNext || _wmi.credits.outstanding)
            return nullptr;
        if (!_connectionCommand.syncFromDevice() || !_ceSrcRings[3].syncFromDevice())
            return "disconnect-ce-sync";
        s.wmiOwned = false;
        AthSecurity::wipe(_connectionCommand.virtualAddress(), 256);
    }
    // An early unmap of every AP peer also makes the key removal complete.
    // We have already drained CE3 and returned its WMI credit above; a NONE for
    // another cast/ID cannot release a live peer's pending key operation.
    if ((s.disconnect == DisconnectStage::ClearPair || s.disconnect == DisconnectStage::ClearGroup) && !s.securityAck && s.peerCount)
        return nullptr;
    if (s.disconnect == DisconnectStage::DeletePeer) {
        if (s.peerCount)
            return nullptr;
        // Linux also waits for PEER_DELETE_RESP when SYNC_DELETE_CMDS is advertised.
        if ((_wmi.serviceBitmap[92 / 4] & (1u << (92 % 4))) && !s.deleteReply)
            return nullptr;
        s.peerCreateIssued = false;
    }
    if (s.disconnect == DisconnectStage::Stop && !s.stopReply)
        return nullptr;
    if (s.disconnect == DisconnectStage::Stop) {
        s.vdevStartIssued = s.vdevStarted = s.vdevUp = false;
    }
    if (s.disconnect == DisconnectStage::Barrier) {
        if (!_connectionEcho.replyReceived || _rxSetup.pendingMPDUs)
            return nullptr;
        Ath10k::resetDisconnected(s);
        _connectionEcho = {};
        _controlOwner = nullptr;
        ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: [connection] disconnect-complete count=%u; runtime and RX ring retained, ready to reconnect\n", s.disconnectCount);
    } else {
        s.disconnect = static_cast<DisconnectStage>(static_cast<UInt32>(s.disconnect) + 1);
        if (!s.secure && s.disconnect == DisconnectStage::ClearPair)
            s.disconnect = DisconnectStage::DeletePeer;
        s.submitted = false;
        s.sinceMs = nowMs;
    }
    publishConnection();
    return nullptr;
}

// Data-only pipeline. Management/EAPOL retain the existing serial path; the
// two paths never own CE4 concurrently. Work-loop gating serializes all access.
const char *Ath10kPCIDevice::submitDataPacket(const UInt8 *data, UInt32 bytes, UInt64 nowMs)
{
    auto &s = _connection;
    if (powerIOBlocked() || !data || bytes < 14 || bytes > Ath10k::kEthernetFrameMax || !Ath10k::ethernetFrameAllowed(data, bytes) || !_wmiLive.active || _dmaQuarantine || Ath10k::dataTXBlocked(s))
        return "data-tx-not-ready";
    const UInt8 tid = Ath10k::txPriorityTID(s, data, bytes);
    if (tid == 255) {
        ++s.txAdmissionDropped;
        return nullptr;
    }
    UInt32 index = 0;
    while (index < Ath10k::kDataTxSlots && s.dataTX[index].owned)
        ++index;
    if (index == Ath10k::kDataTxSlots)
        return "data-tx-slot-accounting";
    auto &buf = _dataBuffers[index];
    auto &slot = s.dataTX[index];
    if ((!buf.payload.allocated() && !buf.payload.allocate(2048, 128, _dmaMapper, Ath10kDMABuffer::Role::Payload)) || (!buf.command.allocated() && !buf.command.allocate(256, 128, _dmaMapper)) || (!buf.fragments.allocated() && !buf.fragments.allocate(16, 16, _dmaMapper)))
        return "data-tx-allocation";
    if (!Ath10k::dmaSpan32(buf.payload.dmaAddress(), 2048) || !Ath10k::dmaSpan32(buf.command.dmaAddress(), 256) || !Ath10k::dmaSpan32(buf.fragments.dmaAddress(), 16))
        return "data-tx-dma-span";
    const UInt32 entries = Ath10k::kCEHostConfig[4].srcEntries;
    // P1-02：热路径只读 CE4 的 producer(index) 与 consumer，避免每包读取
    // 14 个寄存器的完整 snapshot。环结构（srcBase/srcSize/ctrl1/字节序）
    // 建立时已校验，这里按 kDataTXStructCheckInterval 的有界周期重新做一次
    // 完整 snapshot 复验：硬件被复位/重编程最多在一个周期内被发现并 fail-closed。
    UInt32 producer = 0xffffffffu, consumer = 0xffffffffu;
    if (!s.dataStructCheckCountdown) {
        Ath10k::CESnapshot snap {};
        if (!Ath10k::readCESnapshot(_regs, 4, snap) || !validateBMIPipeStructure(4, snap))
            return "data-tx-ce-state";
        producer = snap.srcWriteIndex;
        consumer = snap.currentSrcRead;
        s.dataStructCheckCountdown = Ath10k::kDataTXStructCheckInterval;
        ++s.dataStructChecks;
    } else {
        const UInt32 ceBase = Ath10k::ceBaseAddress(4);
        if (!_regs.read32(ceBase + Ath10k::kCESrcWriteIndex, producer) || !_regs.read32(ceBase + Ath10k::kCECurrentSrcRead, consumer))
            return "data-tx-ce-state";
    }
    if (s.dataStructCheckCountdown)
        --s.dataStructCheckCountdown;
    if (producer >= entries || consumer >= entries)
        return "data-tx-ce-state";
    if (!s.dataPending) {
        if (consumer != producer)
            return "data-tx-ce-not-idle";
        s.dataWrite = s.dataRead = producer;
    }
    if (producer != s.dataWrite || Ath10k::ceRingNext(s.dataWrite, entries) == consumer)
        return "data-tx-ce-producer";
    if (!_ceSrcRings[4].syncFromDevice())
        return "data-tx-ring-sync";
    bcopy(data, buf.payload.virtualAddress(), bytes); // DMA length bounds the payload; no per-packet 2KiB clear.
    auto *frags = static_cast<UInt8 *>(buf.fragments.virtualAddress());
    bzero(frags, 16);
    Ath10k::htcWriteLE32(frags, static_cast<UInt32>(buf.payload.dmaAddress()));
    Ath10k::htcWriteLE32(frags + 4, bytes);
    do {
        s.txId = static_cast<UInt16>((s.txId + 1) % 1056);
    } while (Ath10k::dataTxSlotForID(s, s.txId) >= 0);
    const UInt32 length = Ath10k::buildHTTPacket(static_cast<UInt8 *>(buf.command.virtualAddress()), 256, data, bytes,
                                                 static_cast<UInt32>(buf.payload.dmaAddress()), static_cast<UInt32>(buf.fragments.dmaAddress()), _htcHTTData.endpoint, s, false);
    if (!length || !buf.payload.syncForDevice() || !buf.fragments.syncForDevice() || !buf.command.syncForDevice())
        return "data-tx-buffer-sync";
    auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[4].virtualAddress());
    auto &desc = ring[s.dataWrite];
    bzero(&desc, sizeof(desc));
    desc.address = static_cast<UInt32>(buf.command.dmaAddress());
    desc.nbytes = static_cast<UInt16>(length);
    desc.flags = static_cast<UInt16>(_htcHTTData.endpoint << 2);
    if (!_ceSrcRings[4].syncForDevice())
        return "data-tx-ring-publish";
    const UInt32 next = Ath10k::ceRingNext(s.dataWrite, entries);
    const UInt32 previousWrite = s.dataWrite, previousHigh = s.dataHigh;
    slot = {};
    slot.id = s.txId;
    slot.ceNext = next;
    slot.bytes = bytes;
    slot.sinceMs = nowMs;
    slot.owned = true;
    ++s.dataPending;
    s.dataWrite = next;
    if (s.dataPending > s.dataHigh)
        s.dataHigh = s.dataPending;
    // The MMIO access hook can reject a write before it reaches the device
    // (for example during a transient power transition). In that case no
    // ownership was transferred and the queue may safely retry the same mbuf.
    // Once the write is granted, descriptor ownership is committed: a stale
    // readback is held as pending until serviceDataTX observes it or times out.
    OSSynchronizeIO();
    UInt32 back = 0xffffffffu;
    const UInt32 address = Ath10k::ceBaseAddress(4) + Ath10k::kCESrcWriteIndex;
    const auto writeResult = _regs.write32Result(address, next);
    if (writeResult != Ath10kRegisterIO::AccessResult::Granted) {
        slot = {};
        --s.dataPending;
        s.dataWrite = previousWrite;
        s.dataHigh = previousHigh;
        ++s.dataDoorbellDeferred;
        return "data-tx-doorbell-retryable";
    }
    const auto readbackResult = _regs.read32Result(address, back);
    if (readbackResult != Ath10kRegisterIO::AccessResult::Granted || back != next) {
        ++s.dataDoorbellUnconfirmed;
        ATH10K_LOG_WARN_RL("tx", 64, "doorbell-unconfirmed next=%u readback=%u pending=%u",
                           next, back, s.dataPending);
    }
    if (tid < 8)
        ++s.txTID[tid];
    ++s.txAC[tid < 8 ? Ath10k::txAccessCategory(tid) : 0];
    ++s.httSequence;
    return nullptr;
}
const char *Ath10kPCIDevice::serviceDataTX(UInt64 nowMs)
{
    serviceRXReorder(nowMs);
    auto &s = _connection;
    // A stall is a level, not a completion edge. In particular, the last
    // completion can arrive while radio/management/EAPOL still blocks TX.
    // Retry from the worker even with no outstanding DMA descriptors.
    auto resumeQueue = [&]() {
        if (_dataTXStalled && networkEnabled() && networkLinkUp() && _wmiLive.active && !powerIOBlocked() && !Ath10k::dataTXBlocked(s) && s.dataPending <= Ath10k::kDataTxSlots * 3 / 4 && getOutputQueue()) {
            _dataTXStalled = false;
            s.txWakePending = false;
            ++_perf.txWakeups;
            getOutputQueue()->service(1); // async; never recurse into outputPacket
        }
    };
    if (!s.dataPending) {
        s.dataStallArmed = false;
        // A lost firmware WAKE can stall the first packet, before any DMA
        // is posted. Bound this case only when the host actually has demand.
        if (_dataTXStalled && networkEnabled() && networkLinkUp() && _wmiLive.active && s.txPauseMask && s.stage == Ath10k::LinkStage::Connected && s.portAuthorized && !s.cancelRequested && s.disconnect == Ath10k::DisconnectStage::None) {
            if (!s.dataPauseArmed) {
                s.dataPauseArmed = true;
                s.dataPauseSinceMs = nowMs;
            }
            const UInt64 limit = _wmiScan.completed ? 30000 : Ath10k::kWMIScanHostMs;
            if (nowMs >= s.dataPauseSinceMs && nowMs - s.dataPauseSinceMs >= limit) {
                ++s.dataTimeouts;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] tx-watchdog reason=pause-timeout pending=0 pause=0x%x scan-active=%u\n", s.txPauseMask, !_wmiScan.completed);
                return "data-tx-pause-timeout";
            }
        } else
            s.dataPauseArmed = false;
        resumeQueue();
        return nullptr;
    }
    const UInt32 entries = Ath10k::kCEHostConfig[4].srcEntries, mask = entries - 1;
    auto oldestPendingAge = [&]() {
        UInt64 age = 0;
        for (const auto &slot : s.dataTX)
            if (slot.owned && nowMs >= slot.sinceMs && nowMs - slot.sinceMs > age)
                age = nowMs - slot.sinceMs;
        return age;
    };
    Ath10k::CESnapshot snap {};
    if (!Ath10k::readCESnapshot(_regs, 4, snap) || !validateBMIPipeStructure(4, snap) || snap.srcWriteIndex != s.dataWrite || snap.currentSrcRead >= entries) {
        ATH10K_LOG_ERROR_RL("tx", 64, "completion-ce-invalid ce=4 write=%u expected-write=%u read=%u entries=%u pending=%u",
                            snap.srcWriteIndex, s.dataWrite, snap.currentSrcRead, entries, s.dataPending);
        if (oldestPendingAge() >= 5000) {
            ++s.dataTimeouts;
            return "data-tx-completion-ce-timeout";
        }
        return nullptr;
    }
    const UInt32 moved = (snap.currentSrcRead - s.dataRead) & mask, queued = (s.dataWrite - s.dataRead) & mask;
    if (moved > queued) {
        ATH10K_LOG_ERROR("tx", "ce-overrun ce=4 read=%u data-read=%u write=%u moved=%u queued=%u pending=%u",
                         snap.currentSrcRead, s.dataRead, s.dataWrite, moved, queued, s.dataPending);
        return "data-tx-ce-overrun";
    }
    if (moved && !_ceSrcRings[4].syncFromDevice()) {
        if (oldestPendingAge() >= 5000) {
            ++s.dataTimeouts;
            ATH10K_LOG_ERROR("tx", "completion-sync-timeout ce=4 read=%u data-read=%u write=%u pending=%u oldest-age-ms=%llu",
                             snap.currentSrcRead, s.dataRead, s.dataWrite, s.dataPending, oldestPendingAge());
            return "data-tx-completion-sync-timeout";
        }
        return nullptr;
    }
    const bool blocked = s.txPauseMask || !_wmiScan.completed;
    bool progress = false;
    UInt32 oldest = Ath10k::kDataTxSlots;
    UInt64 oldestAge = 0;
    auto report = [&](const char *reason, UInt32 index, UInt64 age) {
        const auto &slot = s.dataTX[index];
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: [connection] tx-watchdog reason=%s slot=%u id=%u age-ms=%llu bytes=%u pending=%u ce-consumed=%u htt-complete=%u ce-read=%u ce-write=%u pause=0x%x scan-active=%u stage=%u disconnect=%u channel=%u\n",
                          reason, index, slot.id, age, slot.bytes, s.dataPending, slot.ceConsumed, slot.complete,
                          snap.currentSrcRead, snap.srcWriteIndex, s.txPauseMask, !_wmiScan.completed,
                          static_cast<UInt32>(s.stage), static_cast<UInt32>(s.disconnect), s.operatingChannel);
    };
    // P1-04：TX completion 也有明确配额与时间片。同一轮内可能被调用两次
    // （serviceConnection 与 serviceRuntime 末尾），配额按整轮累计。单次
    // 独立调用（无服务轮）没有竞争类别，允许扫描完整窗口。
    const UInt32 txClass = Ath10k::runtimeServiceIndex(Ath10k::RuntimeServiceClass::TX);
    const UInt32 txServedBefore = _service.active() ? _service.pass.served[txClass] : 0;
    const UInt32 txQuota = !_service.active() ? Ath10k::kDataTxSlots
                                              : (txServedBefore < Ath10k::kRuntimeServiceQuota[txClass]
                                                     ? Ath10k::kRuntimeServiceQuota[txClass] - txServedBefore
                                                     : 0);
    UInt32 txServed = 0;
    bool truncated = false;
    const UInt64 txDeadlineNS = _service.deadlineFor(Ath10k::RuntimeServiceClass::TX, Ath10k::uptimeNS());
    for (UInt32 i = 0; i < Ath10k::kDataTxSlots; ++i) {
        if (txServed >= txQuota ||
            ((i & 15) == 0 && Ath10k::RuntimeServiceState::expiredAt(txDeadlineNS, Ath10k::uptimeNS()))) {
            truncated = true;
            break;
        }
        auto &slot = s.dataTX[i];
        if (!slot.owned)
            continue;
        ++txServed;
        if (!slot.ceConsumed) {
            const UInt32 distance = (slot.ceNext - s.dataRead) & mask;
            if (distance && distance <= moved) {
                if (!_dataBuffers[i].command.syncFromDevice()) {
                    if (oldestPendingAge() >= 5000) {
                        ++s.dataTimeouts;
                        ATH10K_LOG_ERROR("tx", "command-sync-timeout slot=%u pending=%u age-ms=%llu bytes=%u",
                                         i, s.dataPending, nowMs - slot.sinceMs, slot.bytes);
                        return "data-tx-command-sync-timeout";
                    }
                    return nullptr;
                }
                slot.ceConsumed = true;
                progress = true;
                const UInt64 latency = nowMs - slot.sinceMs;
                ++s.dataCECount;
                s.dataCETimeMs += latency;
                if (latency > s.dataCEMaxMs)
                    s.dataCEMaxMs = latency;
            }
        }
        if (slot.complete && !slot.httObserved) {
            slot.httObserved = true;
            const UInt64 latency = nowMs - slot.sinceMs;
            ++s.dataHTTCount;
            s.dataHTTTimeMs += latency;
            if (latency > s.dataHTTMaxMs)
                s.dataHTTMaxMs = latency;
        }
        if (slot.ceConsumed && slot.complete) {
            if (slot.status) {
                ATH10K_LOG_WARN_RL("tx", 64, "htt-status status=%u slot=%u bytes=%u age-ms=%llu pending=%u",
                                   slot.status, i, slot.bytes, static_cast<unsigned long long>(nowMs - slot.sinceMs), s.dataPending);
                ++s.txErrors;
                if (slot.status == 2)
                    ++s.dataNoAck;
                else
                    ++s.dataDiscard;
            } else {
                ++s.txPackets;
                s.txBytes += slot.bytes;
            }
            const UInt64 elapsed = nowMs - slot.sinceMs;
            s.dataLatencyMs += elapsed;
            if (elapsed > s.dataLatencyMaxMs)
                s.dataLatencyMaxMs = elapsed;
            ++s.dataCompleted;
            slot.owned = false;
            --s.dataPending;
            progress = true;
        } else {
            const UInt64 age = nowMs >= slot.sinceMs ? nowMs - slot.sinceMs : 0;
            if (oldest == Ath10k::kDataTxSlots || age > oldestAge) {
                oldest = i;
                oldestAge = age;
            }
            // CE must consume the command even when radio transmission is
            // paused. Teardown also keeps its original bounded drain policy.
            if (age >= 5000 && (!slot.ceConsumed || s.disconnect != Ath10k::DisconnectStage::None || s.stage != Ath10k::LinkStage::Connected || !s.portAuthorized)) {
                ++s.dataTimeouts;
                report(!slot.ceConsumed ? "ce-timeout" : "drain-timeout", i, age);
                return "data-tx-completion-timeout";
            }
            if (age >= 5000 && !slot.waitReported) {
                slot.waitReported = true;
                ++s.dataDelayed;
                report("firmware-retained", i, age);
            }
        }
    }
    _service.pass.served[txClass] = txServedBefore + txServed;
    if (truncated) {
        // 只扫描了部分 slot 时绝不能推进 dataRead：被跳过的、CE 已消费的
        // slot 将永远得不到 ceConsumed 标记，最终误报 5 s 超时。剩余工作
        // 由下一轮（1 ms 续调度）继续。
        _service.truncate(Ath10k::RuntimeServiceClass::TX);
        return nullptr;
    }
    s.dataRead = snap.currentSrcRead;
    if (s.dataPending && oldest == Ath10k::kDataTxSlots)
        return "data-tx-slot-accounting";
    if (!s.dataPending) {
        s.dataStallArmed = s.dataPauseArmed = false;
    } else if (blocked) {
        // STOP/Wake and scan can legitimately defer HTT replies. Do not charge
        // that interval to a full-queue stall; a stuck pause remains bounded.
        s.dataStallArmed = false;
        if (!s.dataPauseArmed) {
            s.dataPauseArmed = true;
            s.dataPauseSinceMs = nowMs;
        }
        const UInt64 pauseLimit = _wmiScan.completed ? 30000 : Ath10k::kWMIScanHostMs;
        if (nowMs >= s.dataPauseSinceMs && nowMs - s.dataPauseSinceMs >= pauseLimit) {
            ++s.dataTimeouts;
            report("pause-timeout", oldest, oldestAge);
            return "data-tx-pause-timeout";
        }
    } else {
        s.dataPauseArmed = false;
        // Match Linux's pending-ID ownership: keep each payload until its real
        // HTT reply, and detect loss of queue progress rather than frame age.
        if (s.dataPending < Ath10k::kDataTxSlots)
            s.dataStallArmed = false;
        else {
            if (progress || !s.dataStallArmed) {
                s.dataStallArmed = true;
                s.dataStallSinceMs = nowMs;
            }
            if (nowMs >= s.dataStallSinceMs && nowMs - s.dataStallSinceMs >= 5000) {
                ++s.dataTimeouts;
                report("queue-stalled", oldest, oldestAge);
                return "data-tx-completion-timeout";
            }
        }
    }
    resumeQueue();
    return nullptr;
}
