void Ath10kPCIDevice::deliverNetworkRX(const UInt8 *data, UInt8 status, UInt16 peer, UInt16 indicatedLength, UInt32 availableBytes, bool discardFlagSource)
{
    if (_connection.cancelRequested || _connection.disconnect != Ath10k::DisconnectStage::None || !networkEnabled() || !_networkInterface || _connection.stage != Ath10k::LinkStage::Connected)
        return;
    if (!data || availableBytes < 300) {
        _rxBatch.failed = true;
        Ath10k::rxBatchDrop(_connection, _rxBatch, Ath10k::ConnectionState::Length);
        return;
    }
    const UInt32 mode = (Ath10k::connLE32(data + 32) >> 8) & 3;
    const UInt16 fc = availableBytes >= 324 ? Ath10k::htcReadLE16(data + 300) : 0;
    if (status == 1 && availableBytes >= 324 && (mode == 0 || mode == 1) && ((fc & 0x400) || (Ath10k::htcReadLE16(data + 322) & 15))) {
        uint64_t tick = 0, ns = 0;
        clock_get_uptime(&tick);
        absolutetime_to_nanoseconds(tick, &ns);
        UInt32 normalized = 0;
        const int result = _rxDefrag.receive(_connection, data, availableBytes, peer, indicatedLength, ns / 1000000u, _rxNormalized, normalized);
        if (result <= 0) {
            _rxBatch.failed = true;
            return;
        }
        data = _rxNormalized;
        availableBytes = normalized;
        indicatedLength = 0;
    } else if (status == 1 && mode == 0) {
        UInt32 normalized = 0;
        if (!Ath10k::normalizeRawRX(data, availableBytes, indicatedLength, _rxNormalized, normalized)) {
            _rxBatch.failed = true;
            Ath10k::rxBatchDrop(_connection, _rxBatch, Ath10k::ConnectionState::Decap);
            return;
        }
        data = _rxNormalized;
        availableBytes = normalized;
        indicatedLength = 0;
    }
#if ATH10K_PERF_COUNTERS
    const UInt32 stagedFrames = _rxBatch.count, stagedBytes = _rxBatch.used;
#endif
    if (!Ath10k::appendRXBatch(_connection, _rxBatch, data, availableBytes, status, peer, indicatedLength, discardFlagSource)) {
        // 这 6 个属性由对端完全控制的内容触发。每个失败帧都写注册表会被
        // 空口速率放大（每拍最多 64 帧 × 6 次 setProperty），因此只保留
        // 首个样本，之后每 256 次刷新一次，其余仅计数。
        ++_rxServiceScratch.decodeFailures;
        _rxServiceScratch.decodeFailureValid = true;
        _rxServiceScratch.lastAttention = Ath10k::connLE32(data + 4);
        _rxServiceScratch.lastDecap = (Ath10k::connLE32(data + 32) >> 8) & 3;
        _rxServiceScratch.lastDescriptorLength = Ath10k::connLE32(data + 24) & 0x3fff;
        _rxServiceScratch.lastIndicatedLength = indicatedLength;
        _rxServiceScratch.lastPeer = peer;
        _rxServiceScratch.lastStatus = status;
    }
#if ATH10K_PERF_COUNTERS
    // appendRXBatch 逐帧复制到 RXBatch.data：用批次增量度量真实复制字节。
    // 校验失败时已发生的复制同样计入（字节确实被复制过）。
    _perf.rxFrameCopies += _rxBatch.count - stagedFrames;
    _perf.rxFrameCopyBytes += _rxBatch.used - stagedBytes;
#endif
}
void Ath10kPCIDevice::releaseRXFrames(const Ath10k::RXFrames &f)
{
    auto &s = _connection;
    if (!f.count || s.cancelRequested || !networkEnabled() || !_networkInterface || s.stage != Ath10k::LinkStage::Connected || s.disconnect != Ath10k::DisconnectStage::None)
        return;
    if (s.secure && f.rxKeyEpoch != s.rxKeyEpoch) {
        Ath10k::rxDrop(s, Ath10k::ConnectionState::Key);
        return;
    }
    if (s.secure)
        for (UInt32 i = 0; i < f.count; ++i) {
            const UInt8 *frame = f.data + f.offsets[i];
            if (frame[12] == 0x88 && frame[13] == 0x8e) {
                if (f.lengths[i] > 512 || !Ath10k::sameMAC(frame + 6, s.bssid)) {
                    ATH10K_LOG_WARN_RL("rx", 32, "eapol-invalid length=%u batch=%u index=%u stage=%u",
                                       f.lengths[i], f.count, i, static_cast<UInt32>(s.stage));
                    Ath10k::rxDrop(s, Ath10k::ConnectionState::EAPOL);
                    return;
                }
            } else if (!s.portAuthorized) {
                Ath10k::rxDrop(s, Ath10k::ConnectionState::Port);
                return;
            } else if (!(Ath10k::connLE32(f.descriptor + 12) & (1u << 13))) {
                Ath10k::rxDrop(s, Ath10k::ConnectionState::Plaintext);
                return;
            }
        }
    // 队列满时只丢该帧（下面的逐帧分支已经处理），不再整批丢弃：同批次的
    // 普通数据帧不应因为握手报文拥塞被一起丢掉。
    if (!Ath10k::acceptSecureRX(s, f.descriptor, f.data + f.offsets[0], f.lengths[0], f.peer)) {
        if (s.rxLastReason == Ath10k::ConnectionState::Security) {
            s.rxSecurity.msduCount = f.count;
            s.rxSecurity.nativeValid = f.nativeHeaderValid;
            for (UInt32 i = 0; i < 24; ++i)
                s.rxSecurity.nativeHeader[i] = f.nativeHeaderValid ? f.nativeHeader[i] : 0;
        }
        Ath10k::rxDrop(s, s.rxLastReason);
        return;
    }
    if (f.count > 1)
        s.rxAmsduSubframes += f.count;
    for (UInt32 i = 0; i < f.count; ++i) {
        const UInt8 *frame = f.data + f.offsets[i];
        const UInt32 length = f.lengths[i];
        if (s.secure && frame[12] == 0x88 && frame[13] == 0x8e) {
            if (length > 512 || s.eapolCount == 4 || !Ath10k::sameMAC(frame + 6, s.bssid)) {
                ATH10K_LOG_WARN_RL("rx", 32, "eapol-drop length=%u queued=%u stage=%u peer=%u",
                                   length, s.eapolCount, static_cast<UInt32>(s.stage), f.peer);
                Ath10k::rxDrop(s, Ath10k::ConnectionState::EAPOL);
                continue;
            }
            // 内核只检查 EAPOL-Key 的结构和 RSN 描述符。Replay Counter、M3
            // 和 MIC 的可信性由 Supplicant 判定；在 MIC 验证前，绝不推进任何
            // 可信重放状态，也不设置可用于 Authorize 的 M3 标记。
            UInt16 keyInfo = 0;
            UInt64 replay = 0;
            if (!Ath10k::eapolKeyHeader(frame, length, keyInfo, replay)) {
                if (++s.eapolTypeDrops == 1)
                    ATH10K_LOG_WARN_RL("rx", 32, "eapol-type-drop length=%u key-info=0x%04x dropped=%u",
                                       length, keyInfo, s.eapolTypeDrops);
                Ath10k::rxDrop(s, Ath10k::ConnectionState::EAPOL);
                continue;
            }
            bcopy(frame, s.eapolFrames[s.eapolWrite], length);
            s.eapolLength[s.eapolWrite] = static_cast<UInt16>(length);
            s.eapolWrite = (s.eapolWrite + 1) % 4;
            ++s.eapolCount;
        } else if (networkLinkUp() && (!s.secure || s.portAuthorized)) {
            if (!s.multicast.accepts(frame)) {
                ++s.multicast.dropped;
                continue;
            }
            mbuf_t packet = takeRXPacket(length);
            if (!packet || mbuf_copyback(packet, 0, length, frame, MBUF_DONTWAIT)) {
                if (packet)
                    freePacket(packet);
                Ath10k::rxDrop(s, Ath10k::ConnectionState::Allocation);
                continue;
            }
#if ATH10K_PERF_COUNTERS
            // 交付拷贝：mbuf 必须拥有自己的存储，这一份复制无法省略。
            ++_perf.rxMbufCopies;
            _perf.rxMbufCopyBytes += length;
#endif
            const UInt64 started = Ath10k::uptimeNS();
            _networkInterface->inputPacket(packet, length, _ethernetAdapter.rxBatchEnabled() ? IONetworkInterface::kInputOptionQueuePacket : 0);
            _perf.delivery.add(Ath10k::uptimeNS() - started);
            if (_ethernetAdapter.noteRXPacketQueued(Ath10k::kRXDeliveryBatchLimit))
                flushNetworkRX();
            ++s.rxPackets;
            s.rxBytes += length;
        } else
            Ath10k::rxDrop(s, Ath10k::ConnectionState::Port);
    }
}
void Ath10kPCIDevice::flushNetworkRX()
{
    const UInt32 queued = _ethernetAdapter.takeRXQueuedForFlush();
    if (!queued)
        return;
    if (_networkInterface)
        _networkInterface->flushInputQueue();
    ++_perf.rxFlushes;
    if (queued > _perf.rxFlushMax)
        _perf.rxFlushMax = queued;
}
void Ath10kPCIDevice::finishNetworkRX()
{
    uint64_t tick = 0, ns = 0;
    clock_get_uptime(&tick);
    absolutetime_to_nanoseconds(tick, &ns);
    // 紧凑条目只复制实际 payload；destroy 必须在擦除前读取 allocBytes，
    // 否则擦除后无法得到变长分配的真实长度。
    _rxReorder.receive(_connection, _rxBatch, ns / 1000000u,
        [](const Ath10k::RXBatch &b) -> Ath10k::RXReorderEntry * {
            if (!b.count || b.count > Ath10k::kRXSubframes || b.used > Ath10k::kRXBatchBytes)
                return nullptr;
            const UInt32 bytes = Ath10k::rxReorderEntryBytes(b.count, b.used);
            auto *entry = static_cast<Ath10k::RXReorderEntry *>(IOMalloc(bytes));
            if (!entry)
                return nullptr;
            if (!Ath10k::rxReorderPack(*entry, b)) {
                IOFree(entry, bytes);
                return nullptr;
            }
            return entry;
        },
        [this](const Ath10k::RXFrames &frames) { releaseRXFrames(frames); },
        [](Ath10k::RXReorderEntry *entry, UInt32 bytes) { IOFree(entry, bytes); });
}
void Ath10kPCIDevice::serviceRXReorder(UInt64 nowMs)
{
    _rxDefrag.poll(nowMs);
    _rxReorder.poll(_connection, nowMs, [this](const Ath10k::RXFrames &frames) { releaseRXFrames(frames); },
                    [](Ath10k::RXReorderEntry *entry, UInt32 bytes) { IOFree(entry, bytes); });
}

