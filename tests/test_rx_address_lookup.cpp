// P1-06：RX DMA 地址 → Buffer ID 反查回归。
// 覆盖：初始连续池与 refill 迁移后的地址都能 O(1) 命中、未知/未对齐/过期地址
// 被拒绝、探测与负载有界、索引重建后仍正确、以及解析器不再做 1023 项线性扫描。
#include <cassert>
#include <cstring>
#include <vector>
#include "Ath10kRxSetup.hpp"
using namespace Ath10k;
static constexpr UInt32 kChunkBase = 0x20000000u;
static constexpr UInt32 kMigratedBase = 0x50000000u;
static UInt32 poolAddress(UInt32 id)
{
    const UInt32 chunk = httRxChunkOf(id), offset = httRxChunkOffset(id);
    return kChunkBase + chunk * kHTTRxChunkBytes + offset * kHTTRxBufferBytes;
}
// 初次填 ring 的生产布局：chunk 连续、chunk 内按 2 KiB 步长。
static void fillPool(RxSetupState &state)
{
    rxAddressIndexClear(state);
    for (UInt32 id = 0; id < kHTTRxPosted; ++id) {
        state.addresses[id] = poolAddress(id);
        rxAddressIndexInsert(state, id);
    }
}
// refill 之后 Buffer 迁移到各自独立的 DMA 映射。
static void migrate(RxSetupState &state, UInt32 id)
{
    state.addresses[id] = kMigratedBase + id * 0x4000u;
    rxAddressIndexInsert(state, id);
}
static void poolLookup()
{
    RxSetupState state {};
    state.ringOwned = true;
    fillPool(state);
    assert(state.addressIndexUsed == kHTTRxPosted);
    for (UInt32 id = 0; id < kHTTRxPosted; ++id) {
        UInt32 found = 0xffffffffu;
        assert(rxBufferIdForAddress(state, poolAddress(id), found) && found == id);
    }
    assert(!state.paddrAddressLookupMisses && !state.paddrAddressLookupFallbacks);
    // 单次查找的探测长度远小于线性扫描的 1023 项。
    assert(state.paddrAddressLookupWorst <= kRxAddressProbeLimit);
    assert(state.paddrAddressLookupSteps <= kHTTRxPosted * kRxAddressProbeLimit);
    // 未登记地址：0、未对齐、chunk 间隙、越界地址都必须被拒绝。
    const UInt32 unknown[] = { 0, 1, poolAddress(0) + 4, kChunkBase - kHTTRxBufferBytes, 0xfffff800u, 0x80000000u, kChunkBase + kHTTRxChunks * kHTTRxChunkBytes };
    for (UInt32 address : unknown) {
        UInt32 found = 0xffffffffu;
        assert(!rxBufferIdForAddress(state, address, found));
        assert(found == 0xffffffffu);
    }
    assert(state.paddrAddressLookupMisses == sizeof(unknown) / sizeof(unknown[0]));
}
static void migratedLookup()
{
    RxSetupState state {};
    state.ringOwned = true;
    fillPool(state);
    // 按固定排列顺序迁移全部 Buffer（gcd(661,1023)=1，保证是一个置换），
    // 模拟长期运行后的独立映射状态。
    for (UInt32 n = 0; n < kHTTRxPosted; ++n)
        migrate(state, (n * 661u) % kHTTRxPosted);
    for (UInt32 id = 0; id < kHTTRxPosted; ++id) {
        UInt32 found = 0xffffffffu;
        assert(rxBufferIdForAddress(state, kMigratedBase + id * 0x4000u, found) && found == id);
        // 旧池地址已不再是该 Buffer 的映射，绝不能被反向映射到它。
        found = 0xffffffffu;
        assert(!rxBufferIdForAddress(state, poolAddress(id), found));
        assert(found == 0xffffffffu);
    }
    // 迁移后的地址不再是 chunk 基址的算术平移，证明只能靠索引而不是算术映射。
    assert((state.addresses[1] - state.addresses[0]) != kHTTRxBufferBytes);
    assert(state.paddrAddressLookupWorst <= kRxAddressProbeLimit);
}
static void indexStaysBoundedAndRebuildsCorrectly()
{
    RxSetupState state {};
    state.ringOwned = true;
    fillPool(state);
    const UInt32 rebuildsBefore = state.addressIndexRebuilds;
    // 反复迁移直到触发按 addresses[] 的整体重建。
    for (UInt32 round = 0; round < 4; ++round)
        for (UInt32 id = 0; id < kHTTRxPosted; ++id) {
            state.addresses[id] = kMigratedBase + round * 0x8000000u + id * 0x2000u;
            rxAddressIndexInsert(state, id);
            assert(state.addressIndexUsed <= kRxAddressLoadLimit);
        }
    assert(state.addressIndexRebuilds > rebuildsBefore);
    assert(state.addressIndexUsed <= kRxAddressLoadLimit);
    for (UInt32 id = 0; id < kHTTRxPosted; ++id) {
        UInt32 found = 0xffffffffu;
        assert(rxBufferIdForAddress(state, kMigratedBase + 3 * 0x8000000u + id * 0x2000u, found) && found == id);
    }
}
static std::vector<UInt8> httPaddr(const std::vector<UInt32> &addresses)
{
    // HTT 头 8 字节（type/flags/count 等）+ 8 字节/地址，紧跟在 8 字节 HTC 头之后。
    const UInt32 body = 8 + static_cast<UInt32>(8 * addresses.size());
    std::vector<UInt8> f(8 + body, 0);
    f[0] = 3;
    htcWriteLE16(f.data() + 2, static_cast<UInt16>(body));
    f[8] = 0x12;
    htcWriteLE16(f.data() + 10, 187);
    htcWriteLE16(f.data() + 14, static_cast<UInt16>(addresses.size()));
    for (UInt32 i = 0; i < addresses.size(); ++i) {
        htcWriteLE32(f.data() + 16 + 8 * i, addresses[i]);
        htcWriteLE16(f.data() + 20 + 8 * i, 1500);
    }
    return f;
}
static const char *parse(const std::vector<UInt8> &f, RxSetupState &state)
{
    HTCCreditState credits {};
    credits.initialize(2, 256, 2);
    return parseHTTSetup(f.data(), static_cast<UInt32>(f.size()), 3, credits, state);
}
static void parserUsesBoundedLookup()
{
    RxSetupState state {};
    state.ringOwned = true;
    fillPool(state);
    // 下界：最大指示长度 256 个地址全部命中，总探测次数必须远小于
    // 改造前的 256×1023 线性比较。
    std::vector<UInt32> addresses;
    for (UInt32 n = 0; n < 256; ++n)
        addresses.push_back(poolAddress((n * 4) % kHTTRxPosted));
    assert(!parse(httPaddr(addresses), state));
    assert(state.rxMode == 2 && state.pendingMPDUs == 256 && state.statusWrite == 256);
    for (UInt32 n = 0; n < 256; ++n)
        assert(state.addressPending[(n * 4) % kHTTRxPosted]);
    assert(state.paddrAddressLookups == 256 && !state.paddrAddressLookupFallbacks);
    assert(state.paddrAddressLookupSteps <= 256 * kRxAddressProbeLimit);

    // 未知地址仍然是 ownership 错误，且不会被误映射到任意 Buffer。
    RxSetupState unknown {};
    unknown.ringOwned = true;
    fillPool(unknown);
    assert(!strcmp(parse(httPaddr({ kMigratedBase }), unknown), "htt-paddr-ownership"));
    assert(!unknown.pendingMPDUs);

    // 同一地址重复出现必须是 duplicate，而不是重复提交所有权。
    RxSetupState duplicate {};
    duplicate.ringOwned = true;
    fillPool(duplicate);
    assert(!strcmp(parse(httPaddr({ poolAddress(9), poolAddress(9) }), duplicate), "htt-paddr-duplicate"));
    assert(!duplicate.pendingMPDUs && !duplicate.addressPending[9]);

    // 已 pending 的 Buffer 再次出现仍按 ownership 拒绝。
    RxSetupState pending {};
    pending.ringOwned = true;
    fillPool(pending);
    pending.addressPending[3] = true;
    assert(!strcmp(parse(httPaddr({ poolAddress(3) }), pending), "htt-paddr-ownership"));

    // 迁移后的地址必须能继续被解析，旧地址必须被拒绝。
    RxSetupState migrated {};
    migrated.ringOwned = true;
    fillPool(migrated);
    migrate(migrated, 42);
    assert(!parse(httPaddr({ migrated.addresses[42] }), migrated));
    assert(migrated.pendingMPDUs == 1 && migrated.addressPending[42]);
    RxSetupState stale {};
    stale.ringOwned = true;
    fillPool(stale);
    migrate(stale, 42);
    assert(!strcmp(parse(httPaddr({ poolAddress(42) }), stale), "htt-paddr-ownership"));
}
int main()
{
    static_assert(kRxAddressSlots >= 4 * kHTTRxPosted, "index must keep a 50% load ceiling");
    static_assert(kRxAddressProbeLimit < kRxAddressSlots, "probe limit must fit the table");
    poolLookup();
    migratedLookup();
    indexStaysBoundedAndRebuildsCorrectly();
    parserUsesBoundedLookup();
    return 0;
}
