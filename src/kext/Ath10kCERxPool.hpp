#pragma once

#include <IOKit/IOTypes.h>

namespace Ath10k {

static constexpr UInt32 cerxIsPowerOfTwo(UInt32 value)
{
    return value != 0 && (value & (value - 1u)) == 0;
}

// CE 接收（destination ring）缓冲池的索引记账与统计。
//
// 该类不持有内存、不触碰 MMIO：调用方把 buffer id 映射成 DMA 地址，
// 负责写描述符、同步 ring 与写 doorbell。这样主机测试可以只验证
// 所有权/批量/回绕语义，而内核路径复用同一份实现。
//
// 所有权不变量（descriptor ordinal k 从 0 开始计数）：
//  * 第 k 个描述符占用 slot (baseSlot + k) % entries，引用 buffer (k % capacity)；
//  * 描述符按 slot 递增顺序投递，设备也从 currentDstRead 顺序消费；
//  * buffer 空闲当且仅当 k < postedTotal；
//  * 每次批量投递只允许从 writeSlot() 起连续写 toPost() 个描述符。
//
// entries 与 capacity 都必须是 2 的幂且 capacity 整除 entries，UInt32
// 序号回绕后 slot/buffer 映射仍然成立（2^32 是二者的整数倍）。
class CERxPool {
public:
    struct Counters {
        UInt32 starts = 0;         // 池启动次数
        UInt32 posted = 0;         // 累计投递的描述符数（含启动时已投递的引导描述符）
        UInt32 batches = 0;        // 成功的批量 doorbell 次数
        UInt32 completed = 0;      // 累计完成（消费）的描述符数
        UInt32 lastBatch = 0;      // 最近一次批量投递的描述符数
        UInt32 maxBatch = 0;       // 最大批次大小
        UInt32 maxOutstanding = 0; // 峰值已投递未完成描述符数
        UInt32 repostRetries = 0;  // 可重试的批量投递失败
        UInt32 repostFailures = 0; // 不可重试的批量投递失败
        UInt32 exhaustion = 0;     // 池内已投递描述符耗尽的次数
        UInt32 drops = 0;          // 因所有权不匹配而丢弃的完成
        UInt64 lastRepostLatencyUs = 0;
        UInt64 maxRepostLatencyUs = 0;
    };

    // posted 是启动前已由单 Buffer 路径投递的描述符数（通常为 1：
    // 引导阶段已在 baseSlot 投递了 HTC READY Buffer）。
    bool start(UInt32 entries, UInt32 capacity, UInt32 baseSlot, UInt32 posted)
    {
        stop();
        if (!cerxIsPowerOfTwo(entries) || !cerxIsPowerOfTwo(capacity) ||
            capacity > entries || entries % capacity != 0 ||
            baseSlot >= entries || posted > capacity)
            return false;
        _entries = entries;
        _capacity = capacity;
        _base = baseSlot;
        _posted = posted;
        _consumed = 0;
        _freeSinceValid = false;
        _freeSinceNs = 0;
        // entries/capacity 已验证为 2 的幂，热路径用掩码代替整数除法。
        _slotMask = entries - 1;
        _bufferMask = capacity - 1;
        _active = true;
        ++_counters.starts;
        _counters.posted += posted;
        if (posted > _counters.maxOutstanding)
            _counters.maxOutstanding = posted;
        return true;
    }

    // 停止后仅保留累计统计；索引状态全部失效，重新启动必须重新投递。
    void stop()
    {
        _active = false;
        _entries = 0;
        _capacity = 0;
        _base = 0;
        _posted = 0;
        _consumed = 0;
        _freeSinceValid = false;
        _freeSinceNs = 0;
    }

    bool active() const { return _active; }
    UInt32 entries() const { return _entries; }
    UInt32 capacity() const { return _capacity; }
    UInt32 baseSlot() const { return _base; }
    UInt32 postedTotal() const { return _posted; }
    UInt32 consumedTotal() const { return _consumed; }
    UInt32 outstanding() const { return _active ? _posted - _consumed : 0; }
    UInt32 freeCount() const { return _active ? _capacity - outstanding() : 0; }
    // 下一次批量投递需要写的描述符数量：所有空闲 Buffer 都必须回到 ring，
    // 否则池会随运行时间单调缩水。
    UInt32 toPost() const { return _active ? _capacity - _posted + _consumed : 0; }
    bool noOutstanding() const { return outstanding() == 0; }

    UInt32 slotOf(UInt32 ordinal) const { return _active ? (_base + ordinal) & _slotMask : 0xffffffffu; }
    UInt32 bufferOf(UInt32 ordinal) const { return _active ? ordinal & _bufferMask : 0xffffffffu; }
    UInt32 consumerSlot() const { return slotOf(_consumed); }
    UInt32 consumerBuffer() const { return bufferOf(_consumed); }
    UInt32 writeSlot() const { return slotOf(_posted); }

    // 登记一次完成。observedSlot 必须正好是当前 consumer slot；否则说明
    // ring/buffer 所有权已不可信，调用方必须 fail-closed。
    bool complete(UInt32 observedSlot, UInt64 nowNs)
    {
        if (!_active || observedSlot != consumerSlot())
            return false;
        ++_consumed;
        ++_counters.completed;
        if (!_freeSinceValid) {
            _freeSinceValid = true;
            _freeSinceNs = nowNs;
        }
        if (outstanding() == 0)
            ++_counters.exhaustion;
        return true;
    }

    // 批量投递成功后提交索引与统计。
    bool commitPost(UInt32 count, UInt64 nowNs)
    {
        if (!_active || count == 0 || count > toPost())
            return false;
        _posted += count;
        _counters.posted += count;
        ++_counters.batches;
        _counters.lastBatch = count;
        if (count > _counters.maxBatch)
            _counters.maxBatch = count;
        if (outstanding() > _counters.maxOutstanding)
            _counters.maxOutstanding = outstanding();
        if (_freeSinceValid && nowNs >= _freeSinceNs) {
            const UInt64 latencyUs = (nowNs - _freeSinceNs) / 1000u;
            _counters.lastRepostLatencyUs = latencyUs;
            if (latencyUs > _counters.maxRepostLatencyUs)
                _counters.maxRepostLatencyUs = latencyUs;
        }
        _freeSinceValid = false;
        _freeSinceNs = 0;
        return true;
    }

    void failPost(bool retryable)
    {
        if (retryable)
            ++_counters.repostRetries;
        else
            ++_counters.repostFailures;
    }

    void drop()
    {
        ++_counters.drops;
    }

    const Counters &counters() const { return _counters; }

private:
    bool _active = false;
    UInt32 _entries = 0;
    UInt32 _capacity = 0;
    UInt32 _base = 0;
    UInt32 _slotMask = 0;
    UInt32 _bufferMask = 0;
    UInt32 _posted = 0;
    UInt32 _consumed = 0;
    bool _freeSinceValid = false;
    UInt64 _freeSinceNs = 0;
    Counters _counters {};
};

} // namespace Ath10k
