// P1-02：验证数据 TX 热路径只读 CE4 的 producer/consumer 两个索引，完整结构
// snapshot 收敛到有界周期；同时确认 not-idle / producer 判据、doorbell readback
// 与 MMIO 拒绝回滚等既有语义没有回归。
//
// 编译方式与 test_connection.cpp / test_tx_watchdog.cpp 相同：复用 test_connection
// 里的 ConnectionDriver 与 mock CE，只覆写 tx4Consume 观察点。
#define ATH10K_AP_MAINTENANCE_TEST
#include "test_connection.cpp"
#include <cstdio>

class FastpathDriver : public ConnectionDriver {
public:
    UInt8 frame[64] {};
    FastpathDriver()
    {
        connect();
        assert(networkUp && _wmiLive.active);
        // 连接建立后不再自动完成数据包，便于观察提交时刻的 CE4 MMIO。
        _regs.tx4Consume = []() {};
        frame[12] = 8;
        memcpy(frame + 6, _connection.local, 6);
        for (unsigned i = 0; i < Ath10k::kDataTxSlots; ++i) {
            auto &b = _dataBuffers[i];
            b.payload.isAllocated = b.command.isAllocated = b.fragments.isAllocated = false;
            b.payload.iovm = 0x2000000 + i * 0x10000;
            b.command.iovm = b.payload.iovm + 0x1000;
            b.fragments.iovm = b.payload.iovm + 0x2000;
        }
        _regs.tx4Written = _regs.tx4Read = 0;
    }
    const char *submit(UInt64 now = 1800) { return submitDataPacket(frame, sizeof(frame), now); }
    void resetMeter()
    {
        _regs.ce4IndexReads = 0;
        _regs.ce4SnapshotCalls = 0;
    }
};

int main()
{
    static_assert(Ath10k::kDataTXStructCheckInterval >= 2,
                  "结构复验周期必须允许至少一个纯快路径包");

    // 1) 快路径：每个数据包只读 producer/consumer 两个索引 + 1 次 doorbell
    //    readback，不触发完整 14 寄存器 snapshot。
    {
        auto d = std::make_unique<FastpathDriver>();
        d->_connection.dataStructCheckCountdown = 128; // 远离复验点
        const unsigned checks = d->_connection.dataStructChecks;
        d->resetMeter();
        assert(!d->submit(1800));
        assert(d->_regs.ce4SnapshotCalls == 0);
        assert(d->_connection.dataStructChecks == checks);
        assert(d->_regs.ce4IndexReads == 3); // producer + consumer + doorbell readback
        assert(d->_connection.dataPending == 1);
        d->releaseWMIRuntime();
    }

    // 2) 有界结构复验：倒计时到 0 的提交做一次完整 snapshot，随后重新装载周期。
    {
        auto d = std::make_unique<FastpathDriver>();
        d->_connection.dataStructCheckCountdown = 0;
        const unsigned checks = d->_connection.dataStructChecks;
        d->resetMeter();
        assert(!d->submit(1800));
        assert(d->_regs.ce4SnapshotCalls == 1);
        assert(d->_connection.dataStructChecks == checks + 1);
        assert(d->_connection.dataStructCheckCountdown == Ath10k::kDataTXStructCheckInterval - 1);
        d->releaseWMIRuntime();
    }

    // 3) not-idle：空闲但硬件 consumer != producer 时拒绝提交。
    {
        auto d = std::make_unique<FastpathDriver>();
        d->_connection.dataStructCheckCountdown = 128;
        d->_regs.tx4Written = 5;
        d->_regs.tx4Read = 6;
        assert(!strcmp(d->submit(1800), "data-tx-ce-not-idle"));
        assert(d->_connection.dataPending == 0);
        d->releaseWMIRuntime();
    }

    // 4) producer 不一致：软件写指针与硬件 producer 不符时 fail-closed。
    {
        auto d = std::make_unique<FastpathDriver>();
        d->_connection.dataStructCheckCountdown = 128;
        assert(!d->submit(1800));
        const UInt32 write = d->_connection.dataWrite;
        d->_regs.tx4Written = (write + 7) % Ath10k::kCEHostConfig[4].srcEntries;
        assert(!strcmp(d->submit(1801), "data-tx-ce-producer"));
        d->releaseWMIRuntime();
    }

    // 5) doorbell readback 仍保留：读回不一致只记 unconfirmed，已提交 slot 不丢。
    {
        auto d = std::make_unique<FastpathDriver>();
        d->_connection.dataStructCheckCountdown = 0; // snapshot 分支，隔离索引覆盖
        d->resetMeter();
        d->_regs.tx4ReadbackOverrideCount = 1;
        d->_regs.tx4ReadbackOverrideValue = 0xdeadbeefu;
        assert(!d->submit(1800));
        assert(d->_connection.dataDoorbellUnconfirmed == 1);
        assert(d->_regs.ce4IndexReads == 1); // 仅 doorbell readback 一次
        assert(d->_connection.dataPending == 1);
        d->releaseWMIRuntime();
    }

    // 6) MMIO 拒绝回滚：写 doorbell 被 Deferred 时撤回 slot、写指针与高水位。
    {
        auto d = std::make_unique<FastpathDriver>();
        d->_connection.dataStructCheckCountdown = 128;
        d->_regs.tx4DeferWrite = true;
        const UInt32 write = d->_connection.dataWrite;
        assert(!strcmp(d->submit(1800), "data-tx-doorbell-retryable"));
        assert(d->_connection.dataPending == 0);
        assert(d->_connection.dataWrite == write);
        assert(d->_connection.dataDoorbellDeferred == 1);
        d->releaseWMIRuntime();
    }

    return 0;
}
