UInt32 WatchdogDriver::outputPacket(mbuf_t packet, void *)
{
    if (powerIOBlocked() || !networkLinkUp() || !networkEnabled() || !_wmiLive.active || _connection.stage != Ath10k::LinkStage::Connected) {
        ATH10K_LOG_WARN_RL("tx", 256, "drop reason=link-not-ready stage=%u link=%u enabled=%u active=%u power-blocked=%u",
                           static_cast<UInt32>(_connection.stage), networkLinkUp(), networkEnabled(), _wmiLive.active, powerIOBlocked());
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    if (Ath10k::dataTXBlocked(_connection)) {
        _dataTXStalled = true;
        ++_connection.dataStalls;
        switch (Ath10k::dataTXStallReason(_connection)) {
        case Ath10k::DataTxStallReason::Management:
            ++_connection.stallManagement;
            break;
        case Ath10k::DataTxStallReason::FirmwarePause:
            ++_connection.stallFirmwarePause;
            break;
        case Ath10k::DataTxStallReason::Slots:
            ++_connection.stallSlots;
            break;
        case Ath10k::DataTxStallReason::Other:
            ++_connection.stallOther;
            break;
        }
        return kIOReturnOutputStall;
    }
    UInt32 length = static_cast<UInt32>(mbuf_pkthdr_len(packet));
    UInt8 data[Ath10k::kEthernetFrameMax];
    const bool validLength = length >= 14 && length <= sizeof(data);
    const bool copied = validLength && !mbuf_copydata(packet, 0, length, data);
    const bool allowed = copied && Ath10k::ethernetFrameAllowed(data, length);
    const bool local = copied && Ath10k::sameMAC(data + 6, _connection.local);
    if (!copied || !allowed || !local) {
        ATH10K_LOG_WARN_RL("tx", 256, "drop reason=%s length=%u errors=%u stage=%u",
                           !validLength ? "length" : (!copied ? "copy" : (!allowed ? "ethertype" : "source-mac")),
                           length, _connection.txErrors, static_cast<UInt32>(_connection.stage));
        ++_connection.txErrors;
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    const UInt8 tid = Ath10k::txPriorityTID(_connection, data, length);
    if (tid == 255) {
        ATH10K_LOG_WARN_RL("tx", 256, "drop reason=admission length=%u dropped=%u stage=%u",
                           length, _connection.txAdmissionDropped, static_cast<UInt32>(_connection.stage));
        ++_connection.txAdmissionDropped;
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    uint64_t now = 0, ns = 0;
    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &ns);
    const char *error = submitDataPacket(data, length, ns / 1000000u);
    // 提交前的 CE 快照/同步失败是瞬时状态：先让队列重试同一个 mbuf，
    // 连续多次仍失败才拆链路。此处不能释放 packet，否则队列重试会用到
    // 已释放的 mbuf。
    if (error && Ath10k::dataTxErrorRetryable(error) && _connection.txTransientRetries < Ath10k::kDataTxTransientRetries) {
        // IOKit keeps this mbuf queued until service(). No DMA completion
        // is guaranteed after a pre-submit failure, so arm the worker wake.
        _dataTXStalled = true;
        ++_connection.txTransientRetries;
        ++_connection.stallTransient;
        ATH10K_LOG_WARN_RL("tx", 64, "submit-retry reason=%s retries=%u stage=%u",
                           error, _connection.txTransientRetries, static_cast<UInt32>(_connection.stage));
        return kIOReturnOutputStall;
    }
    freePacket(packet);
    if (error) {
        ATH10K_LOG_ERROR("tx", "submit-failed reason=%s stage=%u security=%u tx-errors=%u",
                         error, static_cast<UInt32>(_connection.stage), _connection.securityPhase, _connection.txErrors);
        ++_connection.txErrors;
        _connection.error = error;
        _connection.stage = Ath10k::LinkStage::Failed;
        // stop()/flush() from the output action deadlocks IOOutputQueue. The
        // timer will tear down the runtime after this action has returned.
        return kIOReturnOutputDropped;
    }
    _connection.txTransientRetries = 0;
    return kIOReturnOutputSuccess;
}
