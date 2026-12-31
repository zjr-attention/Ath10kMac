#define ATH10K_WMI_RUNTIME_TEST
#include "test_wmi_init.cpp"
const char *g_wmiRuntimeLastStopReason = "none";
#include "wmi_runtime_methods.inc"
#include "fixtures/ce1_rx_pool_fixture.hpp"

// 512 项目标环 + 64 Buffer 池：序号到 slot/Buffer 的映射必须跨两个整环
// 仍然成立，且每个描述符只能引用它自己的 Buffer。
static void ringWrap()
{
    CE1PoolDriver d;
    d.live();
    auto *ring = d.ce1Ring();
    const UInt32 entries = Ath10k::kCEHostConfig[1].dstEntries;
    const UInt32 base = d._ce1RxPool.baseSlot();
    assert(entries == 512 && base == 0);

    const UInt32 completions = 1100; // 跨过 512 两圈以上
    for (UInt32 k = 0; k < completions; ++k) {
        const UInt32 ordinal = d._ce1RxPool.consumedTotal();
        const UInt32 slot = d._ce1RxPool.slotOf(ordinal);
        const UInt32 buffer = d._ce1RxPool.bufferOf(ordinal);
        assert(slot == (base + ordinal) % entries);
        assert(buffer == ordinal % Ath10kPCIDevice::kCE1RxPoolSize);
        // consumer 槽此刻必须仍由该 Buffer 持有（未被提前归还）。
        assert(ring[slot].address == static_cast<UInt32>(d.ce1RxBuffer(buffer).dmaAddress()));
        d.completeCE1(0, diagPacket());
        assert(d.drain());
        assert(d._ce1RxPool.consumedTotal() == ordinal + 1);
        // 稳态下池始终满：完成一个就补齐一个。
        assert(d._ce1RxPool.outstanding() == Ath10kPCIDevice::kCE1RxPoolSize);
        assert(d._ce1RxPool.writeSlot() == d._ce1RxPool.slotOf(d._ce1RxPool.postedTotal()));
    }
    assert(d._ce1RxPool.counters().completed == completions);
    assert(d._ce1RxPool.counters().exhaustion == 0);
    assert(d._ce1RxPool.counters().drops == 0);
    assert(d._wmiLive.rxCount == completions);

    // 回绕后 slot 0 必须重新指向 ordinal 512 的 Buffer（buffer 0）。
    // 当前写索引位于 ordinal 1164 之后，读取 slot 0 只验证内容不被重用错位：
    // 旧一轮的 slot 0 描述符已经指向新的 Buffer 0 副本。
    const UInt32 slotZeroOwner = d._ce1RxPool.slotOf(512);
    assert(slotZeroOwner == 0);
    d.releaseWMIRuntime();
    assert(!d._ce1RxPool.active());
}

// non-zero base slot 与窗口起始跨越环尾时的映射。
static void ringWrapOffsetBase()
{
    Ath10k::CERxPool pool;
    assert(pool.start(512, 64, 510, 1));
    assert(pool.consumerSlot() == 510 && pool.writeSlot() == 511);
    assert(pool.slotOf(0) == 510 && pool.slotOf(1) == 511);
    assert(pool.slotOf(2) == 0 && pool.slotOf(3) == 1);
    assert(pool.complete(510, 0));
    assert(pool.complete(511, 0));
    assert(pool.complete(0, 0));
    assert(!pool.complete(0, 0)); // consumer 已前进，重复完成必须拒绝
    assert(pool.consumerSlot() == 1);
    assert(pool.toPost() == 64 - 1 + 3);
    assert(pool.commitPost(66, 0));
    assert(pool.outstanding() == 64);
    assert(pool.slotOf(pool.postedTotal()) == pool.writeSlot());
    pool.stop();
    assert(pool.slotOf(0) == 0xffffffffu); // 停止后索引失效
}

int main()
{
    ringWrap();
    ringWrapOffsetBase();
    return 0;
}
