#define ATH10K_WMI_RUNTIME_TEST
#include "test_wmi_init.cpp"
const char *g_wmiRuntimeLastStopReason = "none";
#include "wmi_runtime_methods.inc"
#include "fixtures/ce1_rx_pool_fixture.hpp"

// 批量重投递：一次 drain 内的多次完成合并为少量 doorbell，且每个被释放的
// Buffer 都按序号重新出现在写索引处。
static void batchSizes()
{
    CE1PoolDriver d;
    d.live();
    auto *ring = d.ce1Ring();
    const unsigned postsAtLive = d._regs.rxPosts;

    // 20 个完成：中途在 16 个处触发一次批量，剩余 4 个在批末提交。
    for (UInt32 i = 0; i < 20; ++i)
        d.completeCE1(i, diagPacket());
    assert(d.drain());
    assert(d._wmiLive.rxCount == 20);
    assert(d._regs.rxPosts - postsAtLive == 2);
    assert(d._ce1RxPool.counters().batches == 3); // 启动 1 次 + 本批 2 次
    // 启动时一次投递 63 个，仍是最大批量；运行期单批不超过 kCE1RxRepostBatch。
    assert(d._ce1RxPool.counters().maxBatch == Ath10kPCIDevice::kCE1RxPoolSize - 1);
    assert(d._ce1RxPool.counters().lastBatch == 4);
    assert(d._ce1RxPool.outstanding() == Ath10kPCIDevice::kCE1RxPoolSize);
    // 新投递的 20 个描述符按序号映射到各自的 Buffer。
    for (UInt32 i = 0; i < 20; ++i) {
        const UInt32 ordinal = Ath10kPCIDevice::kCE1RxPoolSize + i;
        const UInt32 slot = d._ce1RxPool.slotOf(ordinal);
        assert(ring[slot].nbytes == 0);
        assert(ring[slot].address ==
               static_cast<UInt32>(d.ce1RxBuffer(ordinal % Ath10kPCIDevice::kCE1RxPoolSize).dmaAddress()));
    }

    // 少于批上限时只在批末提交一次 doorbell。
    const unsigned postsBefore = d._regs.rxPosts;
    for (UInt32 i = 0; i < 5; ++i)
        d.completeCE1(i, pkgPacket());
    assert(d.drain());
    assert(d._regs.rxPosts - postsBefore == 1);
    assert(d._ce1RxPool.counters().lastBatch == 5);

    // 单个完成同样只写一次 doorbell，且不会重复投递同一 Buffer。
    const UInt32 postedBefore = d._ce1RxPool.counters().posted;
    d.completeCE1(0, pkgPacket());
    assert(d.drain());
    assert(d._regs.rxPosts - postsBefore == 2);
    assert(d._ce1RxPool.counters().posted == postedBefore + 1);
    assert(d._ce1RxPool.counters().batches == 5);
    d.releaseWMIRuntime();
}

// 可重试的 ring 状态不一致：已消费事件不得被二次解析，恢复后补投递一次。
static void retryAfterTransientState()
{
    CE1PoolDriver d;
    d.live();
    d.completeCE1(0, pkgPacket());
    const UInt32 rxBefore = d._wmiLive.rxCount;
    d._regs.snapshotOK = false;
    assert(d.drainWMIRuntime() == nullptr); // 本轮回调不报错，挂起待重试
    assert(d._wmiLive.ce1RepostPending && d._wmiLive.ce1RepostRetryable);
    assert(d._wmiLive.rxCount == rxBefore + 1);
    assert(d._ce1RxPool.counters().repostRetries == 1);
    const unsigned posts = d._regs.rxPosts;
    assert(d.drainWMIRuntime() == nullptr);
    assert(d._wmiLive.rxCount == rxBefore + 1); // 不重复解析
    assert(d._regs.rxPosts == posts);           // 不重复投递
    assert(d._ce1RxPool.counters().repostRetries == 2);
    d._regs.snapshotOK = true;
    assert(d.drainWMIRuntime() == nullptr);
    assert(!d._wmiLive.ce1RepostPending);
    assert(d._regs.rxPosts == posts + 1); // 恢复后只补投递一次
    assert(d._ce1RxPool.outstanding() == Ath10kPCIDevice::kCE1RxPoolSize);
    d.releaseWMIRuntime();
}

// 不可重试的 doorbell 失败必须终止运行时（fail-closed）。
static void doorbellFailureIsFatal()
{
    CE1PoolDriver d;
    d.live();
    d.completeCE1(0, pkgPacket());
    d._regs.rxDoorbellFails = true;
    assert(!strcmp(d.drainWMIRuntime(), "runtime-ce1-repost"));
    assert(d._ce1RxPool.counters().repostFailures == 1);
    assert(d._ce1RxPool.counters().repostRetries == 0);
    d._regs.rxDoorbellFails = false;
    d.releaseWMIRuntime();
}

int main()
{
    batchSizes();
    retryAfterTransientState();
    doorbellFailureIsFatal();
    return 0;
}
