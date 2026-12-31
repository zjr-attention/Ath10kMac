#pragma once
// CE1 接收池回归的主机驱动：真实的 production 方法 + 模拟 CE/DMA。
// 每个池 Buffer 拥有唯一 DMA 地址，因此描述符所有权校验才有意义。

class CE1PoolDriver : public InitDriver {
public:
    CE1PoolDriver()
    {
        for (unsigned i = 1; i < kCE1RxPoolSize; ++i) {
            // 让 armCE1RxPool 走真实的 allocate 路径（主机模型默认已分配）。
            _ce1RxPoolBuffers[i].isAllocated = false;
            _ce1RxPoolBuffers[i].iovm = 0x400000ull + 0x1000ull * i;
        }
        // 生产端 _htcReadyBuffer 固定 kHTCReadyBufferBytes；主机模型默认更小。
        _htcReadyBuffer.size = Ath10k::kHTCReadyBufferBytes;
        _htcReadyBuffer.data.resize(Ath10k::kHTCReadyBufferBytes / sizeof(UInt64));
    }

    // 在“当前 consumer 之后第 offset 个描述符”上模拟一次设备完成。
    // offset 必须小于池中已投递但未完成的描述符数量。
    void completeCE1(UInt32 offset, const std::vector<UInt8> &p)
    {
        const bool pooled = _ce1RxPool.active();
        const UInt32 ordinal = (pooled ? _ce1RxPool.consumedTotal() : 0) + offset;
        const UInt32 slot = pooled ? _ce1RxPool.slotOf(ordinal) : _runtimeRxSlot;
        auto &buffer = pooled ? ce1RxBuffer(_ce1RxPool.bufferOf(ordinal)) : _htcReadyBuffer;
        memcpy(buffer.virtualAddress(), p.data(), p.size());
        auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[1].virtualAddress());
        ring[slot].address = static_cast<UInt32>(buffer.dmaAddress());
        ring[slot].nbytes = p.size();
    }

    Ath10k::CEDescriptor32 *ce1Ring()
    {
        return static_cast<Ath10k::CEDescriptor32 *>(_ceDstRings[1].virtualAddress());
    }

    bool drain() { return drainWMIRuntime() == nullptr; }

    // 引导 + WMI INIT + prepareWMIRuntime + 启动 worker 的标准在线状态。
    void live()
    {
        bootstrap();
        assert(runWMIInit());
        for (auto &radio : _wmiRadio)
            radio.completed = true;
        _rxSetup.completed = true;
        _wmiVdevCreate.completed = true;
        _wmiScanChannels.completed = true;
        _wmiScan.completed = true;
        _wmiEcho.completed = true;
        assert(prepareWMIRuntime());
        assert(_wmiWorkLoop->runAction(Ath10kPCIDevice::controlWMIRuntime, this) == 0);
        assert(_wmiLive.active);
    }
};
