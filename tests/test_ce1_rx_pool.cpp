#define ATH10K_WMI_RUNTIME_TEST
#include "test_wmi_init.cpp"
// 运行停止原因字符串位于 production .cpp 的翻译单元作用域。
const char *g_wmiRuntimeLastStopReason = "none";
#include "wmi_runtime_methods.inc"
#include "fixtures/ce1_rx_pool_fixture.hpp"

// 纯索引记账：序号 -> slot/buffer 映射、容量约束与统计。
static void poolArithmetic()
{
    Ath10k::CERxPool pool;
    assert(!pool.active() && pool.outstanding() == 0 && pool.toPost() == 0);
    // 非法配置必须拒绝。
    assert(!pool.start(0, 64, 0, 0));
    assert(!pool.start(512, 0, 0, 0));
    assert(!pool.start(512, 96, 0, 0));  // 容量非 2 的幂
    assert(!pool.start(511, 64, 0, 0));  // ring 非 2 的幂
    assert(!pool.start(512, 1024, 0, 0)); // 容量超过环大小
    assert(pool.start(512, 128, 0, 0));   // 128 也是合法容量（后续用于比较）
    assert(!pool.start(512, 64, 512, 0)); // base slot 越界
    assert(!pool.start(512, 64, 0, 65));  // 已投递超过容量

    // 引导阶段已投递 ordinal 0（HTC READY Buffer）。
    assert(pool.start(512, 64, 0, 1));
    assert(pool.active());
    assert(pool.outstanding() == 1 && pool.freeCount() == 63 && pool.toPost() == 63);
    assert(pool.consumerSlot() == 0 && pool.consumerBuffer() == 0);
    assert(pool.writeSlot() == 1);
    // 完成必须正好落在 consumer slot。
    assert(!pool.complete(1, 5));
    assert(pool.complete(0, 5));
    assert(pool.outstanding() == 0 && pool.freeCount() == 64 && pool.toPost() == 64);
    assert(pool.counters().exhaustion == 1);
    // 批量提交不能超过待投递数量。
    assert(!pool.commitPost(65, 10));
    assert(pool.commitPost(64, 10));
    assert(pool.outstanding() == 64 && pool.counters().posted == 65);
    assert(pool.writeSlot() == 65 && pool.consumerSlot() == 1);
    assert(pool.counters().batches == 1 && pool.counters().lastBatch == 64);
    // 回绕：512 项环在 ordinal 512 处回到 slot 0，buffer 回到 0。
    assert(pool.slotOf(511) == 511 && pool.slotOf(512) == 0);
    assert(pool.bufferOf(63) == 63 && pool.bufferOf(64) == 0 && pool.bufferOf(65) == 1);
    pool.failPost(true);
    pool.failPost(false);
    pool.drop();
    assert(pool.counters().repostRetries == 1 && pool.counters().repostFailures == 1);
    assert(pool.counters().drops == 1);
    // 非零 base slot 也按同一规则回绕。
    assert(pool.start(512, 64, 500, 1));
    assert(pool.consumerSlot() == 500 && pool.writeSlot() == 501);
    assert(pool.slotOf(511) == 499 && pool.slotOf(512) == 500 && pool.slotOf(513) == 501);
    assert(pool.complete(500, 20) && pool.consumerSlot() == 501);
    pool.stop();
    assert(!pool.active() && pool.outstanding() == 0 && pool.toPost() == 0);
}

// 启动：ordinal 0 复用 _htcReadyBuffer，其余描述符一次性批量投递。
static void armAndOwnership()
{
    CE1PoolDriver d;
    d.live();
    assert(d._ce1RxPool.active());
    assert(d._ce1RxPool.capacity() == Ath10kPCIDevice::kCE1RxPoolSize);
    assert(d._ce1RxPool.outstanding() == Ath10kPCIDevice::kCE1RxPoolSize);
    assert(d._ce1RxPool.counters().starts == 1);
    assert(d._ce1RxPool.counters().batches == 1);
    assert(d._ce1RxPool.counters().lastBatch == Ath10kPCIDevice::kCE1RxPoolSize - 1);
    assert(d._ce1RxPool.counters().maxBatch == Ath10kPCIDevice::kCE1RxPoolSize - 1);
    // 单次 doorbell 覆盖整批：写索引停在池尾。
    assert(d._regs.rxWritten == Ath10kPCIDevice::kCE1RxPoolSize);
    auto *ring = d.ce1Ring();
    for (UInt32 slot = 0; slot < Ath10kPCIDevice::kCE1RxPoolSize; ++slot)
        assert(ring[slot].address == static_cast<UInt32>(d.ce1RxBuffer(slot).dmaAddress()));
    assert(ring[Ath10kPCIDevice::kCE1RxPoolSize].address == 0);
    assert(ring[Ath10kPCIDevice::kCE1RxPoolSize].nbytes == 0);
    // 池 Buffer 互不相同，所有权校验才有意义。
    for (UInt32 i = 1; i < Ath10kPCIDevice::kCE1RxPoolSize; ++i)
        assert(d.ce1RxBuffer(i).dmaAddress() != d._htcReadyBuffer.dmaAddress());

    // 一个完成后，被释放的 Buffer 必须重新出现在写索引处。
    d.deliver(1, pkgPacket());
    assert(d.drain());
    assert(d._ce1RxPool.counters().completed == 1);
    assert(d._ce1RxPool.outstanding() == Ath10kPCIDevice::kCE1RxPoolSize);
    assert(d._ce1RxPool.consumerSlot() == 1);
    assert(d._regs.rxWritten == Ath10kPCIDevice::kCE1RxPoolSize + 1);
    assert(ring[Ath10kPCIDevice::kCE1RxPoolSize].address ==
           static_cast<UInt32>(d._htcReadyBuffer.dmaAddress()));

    // 描述符地址不属于该 slot 的 Buffer 时必须 fail-closed 并计入 drops。
    d.deliver(1, pkgPacket());
    ring[d._runtimeRxSlot].address ^= 8;
    assert(!strcmp(d.drainWMIRuntime(), "runtime-rx-descriptor"));
    assert(d._ce1RxPool.counters().drops == 1);
    d.releaseWMIRuntime();
    assert(!d._ce1RxPool.active() && d._ce1RxPool.outstanding() == 0);
}

// 单 Buffer 状态不一致时退回已验证路径，而不是猜测 ring 状态。
static void legacyFallback()
{
    CE1PoolDriver d;
    d.bootstrap();
    assert(d.runWMIInit());
    for (auto &radio : d._wmiRadio)
        radio.completed = true;
    d._rxSetup.completed = true;
    d._wmiVdevCreate.completed = true;
    d._wmiScanChannels.completed = true;
    d._wmiScan.completed = true;
    d._wmiEcho.completed = true;
    // 破坏 slot/next 的相邻关系：池必须拒绝启动。
    d._runtimeRxNext = Ath10k::ceRingNext(d._runtimeRxSlot,
                                          Ath10k::kCEHostConfig[1].dstEntries) + 1;
    const unsigned posts = d._regs.rxPosts;
    assert(d.prepareWMIRuntime());
    assert(!d._ce1RxPool.active());
    assert(d._regs.rxPosts == posts);
    assert(!strcmp(d._wmiLive.status, "prepared"));
    d.releaseWMIRuntime();

    // 分配失败同样只退化，不影响运行时启动。
    CE1PoolDriver noMemory;
    noMemory._ce1RxPoolBuffers[1].allocationFails = true;
    noMemory.bootstrap();
    assert(noMemory.runWMIInit());
    for (auto &radio : noMemory._wmiRadio)
        radio.completed = true;
    noMemory._rxSetup.completed = true;
    noMemory._wmiVdevCreate.completed = true;
    noMemory._wmiScanChannels.completed = true;
    noMemory._wmiScan.completed = true;
    noMemory._wmiEcho.completed = true;
    const unsigned noMemoryPosts = noMemory._regs.rxPosts;
    assert(noMemory.prepareWMIRuntime());
    assert(!noMemory._ce1RxPool.active());
    assert(noMemory._regs.rxPosts == noMemoryPosts);
    noMemory.releaseWMIRuntime();
}

int main()
{
    poolArithmetic();
    armAndOwnership();
    legacyFallback();
    return 0;
}
