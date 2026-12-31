// P1-07：链式 MPDU 拼装复制字节数的可执行测量。
// 目的不是“感觉更快”，而是把每帧实际复制多少字节固定成可回归的数字：
// 旧行为是每个 2 KiB 段都整段复制，新行为只复制实际用到的部分。
#include <cassert>
#include <cstdio>
#include "Ath10kRxSetup.hpp"
using namespace Ath10k;

static UInt32 totalCopied(UInt32 fragments, UInt32 status, UInt32 indicated)
{
    const UInt32 available = fragments * kHTTRxBufferBytes;
    UInt32 total = 0;
    for (UInt32 part = 0; part < fragments; ++part)
        total += rxAssemblyPartBytes(part, status, indicated, available);
    return total;
}
static void directRangeModeIsUntouched()
{
    // status == 1（raw/defrag）按 available 解析，必须整段复制，不做裁剪。
    assert(totalCopied(1, 1, 0) == kHTTRxBufferBytes);
    assert(totalCopied(2, 1, 500) == 2 * kHTTRxBufferBytes);
    assert(totalCopied(4, 1, 4096) == 4 * kHTTRxBufferBytes);
    // 长度未知（indicated == 0）时同样整段复制。
    assert(totalCopied(2, 0, 0) == 2 * kHTTRxBufferBytes);
    // 非链式 MPDU（fragments == 1）始终整段复制，属于直接交付路径。
    assert(totalCopied(1, 0, 0) == kHTTRxBufferBytes);
}
static void shortChainedMpduDropsItsTailCopy()
{
    // 300 字节描述符 + 500 字节载荷 = 800 字节，第二段完全用不到：
    // 旧行为复制 2 × 2048 = 4096 字节，新行为只复制第一段的 2048。
    assert(totalCopied(2, 0, 500) == kHTTRxBufferBytes);
    // 300 + 1500 = 1800 < 2048，同样只需要第一段。
    assert(totalCopied(2, 0, 1500) == kHTTRxBufferBytes);
    // 300 + 2300 = 2600：第二段只需要 552 字节，而不是整段 2048。
    assert(rxAssemblyPartBytes(0, 0, 2300, 4096) == kHTTRxBufferBytes);
    assert(rxAssemblyPartBytes(1, 0, 2300, 4096) == 552);
    assert(totalCopied(2, 0, 2300) == 2600);
    // 三段：300 + 5000 = 5300 → 2048 + 2048 + 1204。
    assert(rxAssemblyPartBytes(2, 0, 5000, 6144) == 1204);
    assert(totalCopied(3, 0, 5000) == 5300);
    // 300 + 1748 = 2048：载荷正好在第一段内结束，第二段一个字节都不用复制。
    assert(rxAssemblyPartBytes(1, 0, 1748, 4096) == 0);
    assert(totalCopied(2, 0, 1748) == kHTTRxBufferBytes);
    // 300 + 3796 = 4096：第二段用满整段，不做裁剪。
    assert(rxAssemblyPartBytes(1, 0, 3796, 4096) == kHTTRxBufferBytes);
    assert(rxAssemblyPartBytes(1, 0, 3780, 4096) == 2032);
}
static void copyIsBoundedByTheAdvertisedSpanAndAlwaysKeepsTheDescriptor()
{
    // 第一段永远整段复制：300 字节描述符 + 802.11 头必须可读，即使指示长度为 1。
    assert(rxAssemblyPartBytes(0, 0, 1, 4096) == kHTTRxBufferBytes);
    assert(rxAssemblyPartBytes(0, 0, 0, 4096) == kHTTRxBufferBytes);
    // 指示长度超过实际可达范围（对端可控字段）时按 available 截断，不能越界复制。
    assert(rxAssemblyPartBytes(1, 0, 65535, 4096) == kHTTRxBufferBytes);
    assert(rxAssemblyPartBytes(3, 0, 65535, 4096) == 0);
    // available 不能超出真实段数：超出部分返回 0，绝不复制到拼装区之外。
    assert(rxAssemblyPartBytes(2, 0, 9000, 3000) == 0);
    assert(rxAssemblyPartBytes(1, 0, 9000, 3000) == 952);
}
static void measuredSavingIsDocumented()
{
    // 典型 1500 字节 A-MSDU 链（2 段）：4096 → 2048 字节，节省 50%。
    const UInt32 before = 2 * kHTTRxBufferBytes, after = totalCopied(2, 0, 1500);
    assert(after * 2 == before);
    // 典型 2 KiB 载荷（2 段）：300 + 2048 = 2348 → 2372 字节而不是 4096。
    assert(totalCopied(2, 0, 2048) == 2348);
    assert(totalCopied(2, 0, 2300) == 2600);
    // 无论怎么裁剪，复制量都不会超过旧行为的整段复制上界。
    for (UInt32 fragments = 1; fragments <= 4; ++fragments)
        for (UInt32 indicated = 0; indicated <= 12000; indicated += 137)
            assert(totalCopied(fragments, 0, indicated) <= fragments * kHTTRxBufferBytes);
}
int main()
{
    directRangeModeIsUntouched();
    shortChainedMpduDropsItsTailCopy();
    copyIsBoundedByTheAdvertisedSpanAndAlwaysKeepsTheDescriptor();
    measuredSavingIsDocumented();
    std::puts("RX assembly copy bytes: 2x2048 with 1500-byte MPDU -> 2048 (50% fewer bytes).");
    return 0;
}
