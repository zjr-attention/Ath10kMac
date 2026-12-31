// P1-03：软件数据 TX 窗口回归（kDataTxSlots 由 -DATH10K_DATA_TX_SLOTS 决定）。
//
// 编译方式与 test_connection.cpp / test_tx_watchdog.cpp 相同；run-tests.sh 以
// 128（默认）与 256（评估）两种配置各编译一次。覆盖：满窗 admission 与
// backpressure、HTT ID 唯一性/命名空间回绕、CE4 环回绕、CE 与 HTT 两个释放
// 条件的独立推进、迟到/未知 completion、满窗看门狗与 teardown 不伪造完成。
#define ATH10K_AP_MAINTENANCE_TEST
#include "test_connection.cpp"
#include <algorithm>
#include <cstdio>
#include <vector>

namespace {
// HTT data completion 的批量上限由两个协议事实共同决定：HTC 数据管道单条消息
// 最大 256 字节（12 字节头 + 2 字节/ID → 122 个），且 ID 计数字段本身只有
// 1 字节（最多 255）。窗口大于单条消息容量时必须拆成多条 completion。
constexpr size_t kMaxCompletionIDs = (256 - 12) / 2;
static_assert(kMaxCompletionIDs <= 255, "ID 计数字段是 1 字节");

std::vector<UInt8> completionBatch(const std::vector<UInt16> &list)
{
    assert(!list.empty() && list.size() <= kMaxCompletionIDs);
    std::vector<UInt8> p((12 + list.size() * 2 + 3) & ~size_t(3));
    p[0] = 1;
    p[8] = 7;
    p[10] = static_cast<UInt8>(list.size());
    Ath10k::htcWriteLE16(p.data() + 2, static_cast<UInt16>(p.size() - 8));
    for (size_t i = 0; i < list.size(); ++i)
        Ath10k::htcWriteLE16(p.data() + 12 + 2 * i, list[i]);
    return p;
}
} // namespace

class WindowDriver : public ConnectionDriver {
public:
    UInt8 frame[64] {};
    std::vector<UInt16> ids;
    WindowDriver()
    {
        connect();
        assert(networkUp && _wmiLive.active);
        // 数据包完全由测试驱动：CE4 默认立即消费，需要“未消费”语义时显式
        // 打开 tx4Timeout 并手动推进 tx4Read。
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
    }
    const char *submit(UInt64 now)
    {
        const char *error = submitDataPacket(frame, sizeof(frame), now);
        if (!error)
            ids.push_back(_connection.txId);
        return error;
    }
    // 填满整个窗口，并验证窗口内 ID 互不重复（1056 命名空间足以支撑满窗）。
    void fill(UInt64 now)
    {
        ids.clear();
        for (UInt32 i = 0; i < Ath10k::kDataTxSlots; ++i)
            assert(!submit(now));
        assert(ids.size() == Ath10k::kDataTxSlots);
        std::vector<UInt16> unique = ids;
        std::sort(unique.begin(), unique.end());
        assert(std::unique(unique.begin(), unique.end()) == unique.end());
    }
    void ceAt(UInt32 index) { _regs.tx4Read = _regs.tx4Written = index; }
    void ceConsume(UInt32 count)
    {
        _regs.tx4Read = (_regs.tx4Read + count) % Ath10k::kCEHostConfig[4].srcEntries;
    }
    // 按协议上限切分为多条 HTT completion，每条消息后立即服务一次：mock CE1
    // 每次只保存一条待消费消息。
    void complete(const std::vector<UInt16> &list, UInt64 now)
    {
        for (size_t i = 0; i < list.size(); i += kMaxCompletionIDs) {
            const size_t last = i + kMaxCompletionIDs < list.size() ? i + kMaxCompletionIDs : list.size();
            deliver(1, completionBatch(std::vector<UInt16>(list.begin() + i, list.begin() + last)));
            tick(now);
        }
    }
};

int main()
{
    constexpr UInt32 entries = Ath10k::kCEHostConfig[4].srcEntries;
    static_assert(Ath10k::kDataTxSlots < entries, "窗口必须远小于 CE4 环容量");

    // 1) 满窗 + CE4/HTT ID 双回绕 + 乱序 completion。
    {
        auto d = std::make_unique<WindowDriver>();
        auto &s = d->_connection;
        d->ceAt(entries - 8); // CE4 索引贴近环尾
        s.txId = 1050;        // HTT ID 贴近 1056 命名空间回绕
        d->fill(1800);
        assert(s.dataPending == Ath10k::kDataTxSlots && s.dataHigh == Ath10k::kDataTxSlots);
        assert(s.dataWrite == (entries - 8 + Ath10k::kDataTxSlots) % entries);
        assert(entries - 8 + Ath10k::kDataTxSlots >= entries); // 确实跨过环尾
        // 满窗后先 drain 才能再入队；这是有界 backpressure，不是丢包。
        assert(!strcmp(d->submit(1801), "data-tx-not-ready"));
        assert(Ath10k::dataTXBlocked(s));
        assert(Ath10k::dataTXStallReason(s) == Ath10k::DataTxStallReason::Slots);
        assert(s.txAdmissionDropped == 0);
        // 先完成后半窗（逆序），再完成前半窗。
        std::vector<UInt16> tail(d->ids.begin() + Ath10k::kDataTxSlots / 2, d->ids.end());
        std::reverse(tail.begin(), tail.end());
        d->complete(tail, 1810);
        assert(s.dataPending == Ath10k::kDataTxSlots / 2);
        assert(s.dataCECount == Ath10k::kDataTxSlots);
        assert(s.dataHTTCount == Ath10k::kDataTxSlots / 2);
        d->complete(std::vector<UInt16>(d->ids.begin(), d->ids.begin() + Ath10k::kDataTxSlots / 2), 1815);
        assert(!s.dataPending && !s.dataStallArmed && !s.dataPauseArmed);
        assert(s.dataCompleted == Ath10k::kDataTxSlots && s.dataHTTCount == Ath10k::kDataTxSlots);
        assert(s.txPackets == Ath10k::kDataTxSlots && s.txBytes == 64 * Ath10k::kDataTxSlots);
        assert(!s.dataTimeouts && !s.txErrors);
        for (const auto &slot : s.dataTX)
            assert(!slot.owned);
        d->releaseWMIRuntime();
    }

    // 2) 释放条件相互独立：CE 未消费时 HTT 完成不得释放 slot，反之亦然。
    {
        auto d = std::make_unique<WindowDriver>();
        auto &s = d->_connection;
        d->ceAt(0);
        d->_regs.tx4Timeout = true; // CE 不再自动消费
        d->fill(1800);
        assert(!d->serviceDataTX(1805));
        assert(s.dataPending == Ath10k::kDataTxSlots && !s.dataCECount);
        // HTT 先到：slot 只置 complete，不释放。
        d->complete(d->ids, 1810);
        assert(s.dataPending == Ath10k::kDataTxSlots && s.dataHTTCount == Ath10k::kDataTxSlots);
        for (const auto &slot : s.dataTX)
            assert(slot.owned && slot.complete && !slot.ceConsumed);
        // CE 追平后同一批 slot 在没有新 completion 的情况下释放。
        d->ceConsume(Ath10k::kDataTxSlots);
        assert(!d->serviceDataTX(1815));
        assert(!s.dataPending && s.dataCompleted == Ath10k::kDataTxSlots);
        assert(s.dataCECount == Ath10k::kDataTxSlots && s.dataCETimeMs == 15 * Ath10k::kDataTxSlots);
        d->releaseWMIRuntime();
    }

    // 3) 迟到/重复 completion：拒绝且不复活 slot，也不改变记账。
    {
        auto d = std::make_unique<WindowDriver>();
        auto &s = d->_connection;
        assert(!d->submit(1800));
        const UInt16 id = s.txId;
        auto single = completionBatch({ id });
        assert(!Ath10k::parseHTTSetup(single.data(), single.size(), 1, d->_wmi.credits, d->_rxSetup, &s));
        d->tick(1805);
        assert(!s.dataPending && !s.dataTX[0].owned);
        const UInt32 completed = s.dataCompleted;
        assert(!strcmp(Ath10k::parseHTTSetup(single.data(), single.size(), 1, d->_wmi.credits, d->_rxSetup, &s), "data-completion-id"));
        assert(!s.dataPending && s.dataCompleted == completed && !s.dataTX[0].owned);
        d->releaseWMIRuntime();
    }

    // 4) 满窗无 completion：5 秒后收敛为超时，slot 不泄漏、不误判完成。
    {
        auto d = std::make_unique<WindowDriver>();
        d->fill(1800);
        assert(!d->serviceDataTX(1810));
        assert(d->_connection.dataStallArmed);
        assert(!d->serviceDataTX(6809));
        assert(!strcmp(d->serviceDataTX(6810), "data-tx-completion-timeout"));
        assert(d->_connection.dataPending == Ath10k::kDataTxSlots && d->_connection.dataTimeouts == 1);
        for (const auto &slot : d->_connection.dataTX)
            assert(slot.owned && !slot.complete);
        d->releaseWMIRuntime();
    }

    // 5) teardown 期间 CE 未确认的 payload 不能被当成已完成释放。
    {
        auto d = std::make_unique<WindowDriver>();
        d->fill(1800);
        assert(Ath10k::requestDisconnect(d->_connection, 2000));
        assert(d->serviceDataTX(6800));
        assert(d->_connection.dataPending == Ath10k::kDataTxSlots && !d->_connection.dataCompleted);
        d->releaseWMIRuntime();
    }

    std::printf("TX window %u-slot passed: full-window admission/backpressure, wrap, out-of-order completion, "
                "independent CE/HTT release, late-ID rejection, watchdog and teardown.\n",
                static_cast<unsigned>(Ath10k::kDataTxSlots));
    return 0;
}
