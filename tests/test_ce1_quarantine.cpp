#define ATH10K_WMI_RUNTIME_TEST
#include "test_wmi_init.cpp"
const char *g_wmiRuntimeLastStopReason = "none";
#include "wmi_runtime_methods.inc"
#include "fixtures/ce1_rx_pool_fixture.hpp"

// DMA 隔离：停止必须让池索引失效，但不得释放仍可能被设备引用的 Buffer。
static void quarantineKeepsBuffers()
{
    CE1PoolDriver d;
    d.live();
    assert(d._ce1RxPool.active());
    const UInt32 posted = d._ce1RxPool.counters().posted;
    d.resetOK = false; // 目标复位失败 → quarantine
    d.releaseWMIRuntime();
    assert(d._dmaQuarantine);
    assert(!d._ce1RxPool.active());
    assert(d._ce1RxPool.outstanding() == 0 && d._ce1RxPool.toPost() == 0);
    // 索引失效不改变累计统计。
    assert(d._ce1RxPool.counters().posted == posted);
    // Buffer 仍归驱动所有：隔离路径不能释放 DMA 映射。
    for (UInt32 i = 1; i < Ath10kPCIDevice::kCE1RxPoolSize; ++i)
        assert(d._ce1RxPoolBuffers[i].allocated());
    // 运行时已停止：不得再触碰 doorbell。
    const unsigned posts = d._regs.rxPosts;
    assert(d.drainWMIRuntime() != nullptr);
    assert(d._regs.rxPosts == posts);
}

// quarantine 期间即使门铃可达也不得重投递（drain 入口即拒绝）。
static void quarantineBlocksRepost()
{
    CE1PoolDriver d;
    d.live();
    d.completeCE1(0, pkgPacket());
    d._dmaQuarantine = true;
    const unsigned posts = d._regs.rxPosts;
    const UInt32 consumed = d._ce1RxPool.consumedTotal();
    assert(d.drainWMIRuntime() != nullptr);
    assert(d._regs.rxPosts == posts);
    assert(d._ce1RxPool.consumedTotal() == consumed); // 隔离时连消费也不登记
    d._dmaQuarantine = false;
    d.releaseWMIRuntime();
    assert(!d._ce1RxPool.active());
}

// 停止会清除挂起重投递状态，避免重启后对旧 ring 重复投递。
static void stopClearsPendingRepost()
{
    CE1PoolDriver d;
    d.live();
    d.completeCE1(0, pkgPacket());
    d._regs.snapshotOK = false;
    assert(d.drainWMIRuntime() == nullptr);
    assert(d._wmiLive.ce1RepostPending);
    d._regs.snapshotOK = true;
    d.releaseWMIRuntime();
    assert(!d._wmiLive.ce1RepostPending && !d._wmiLive.ce1RepostRetryable);
    assert(!d._ce1RxPool.active());
    const unsigned posts = d._regs.rxPosts;
    for (unsigned i = 0; i < 4; ++i)
        assert(d.drainWMIRuntime() != nullptr);
    assert(d._regs.rxPosts == posts);
}

// 新实例（设备重建）重新按池启动，计数按实例累计，不继承旧索引。
static void restartAfterQuarantine()
{
    CE1PoolDriver first;
    first.live();
    first.resetOK = false;
    first.releaseWMIRuntime();
    assert(first._dmaQuarantine && !first._ce1RxPool.active());

    CE1PoolDriver second;
    second.live();
    assert(second._ce1RxPool.active());
    assert(second._ce1RxPool.outstanding() == Ath10kPCIDevice::kCE1RxPoolSize);
    assert(second._ce1RxPool.counters().starts == 1);
    assert(second._ce1RxPool.consumerSlot() == 0);
    assert(second._regs.rxWritten == Ath10kPCIDevice::kCE1RxPoolSize);
    second.deliver(1, pkgPacket());
    assert(second.drain());
    assert(second._ce1RxPool.counters().completed == 1);
    second.releaseWMIRuntime();
    assert(!second._ce1RxPool.active());
}

int main()
{
    quarantineKeepsBuffers();
    quarantineBlocksRepost();
    stopClearsPendingRepost();
    restartAfterQuarantine();
    return 0;
}
