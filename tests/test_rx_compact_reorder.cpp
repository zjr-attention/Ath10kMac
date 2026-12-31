// P1-05：reorder 保存路径改为紧凑变长条目后的存储与语义回归。
// 覆盖：按实际 payload 计费、offsets/lengths/payload/descriptor 往返、
// 几何校验 fail-closed、擦除契约、保留时长统计，以及序号窗口/重复/迟到/
// 超时/DELBA 交付顺序语义不变。
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "Ath10kRX.hpp"
using namespace Ath10k;
static ConnectionState connected()
{
    ConnectionState s;
    s.stage = LinkStage::Connected;
    s.peerId = 7;
    s.peerCount = 1;
    s.peerIDs[0] = 1u << 7;
    const UInt8 local[] = { 2, 1, 2, 3, 4, 5 }, ap[] = { 2, 6, 7, 8, 9, 10 };
    memcpy(s.local, local, 6);
    memcpy(s.bssid, ap, 6);
    s.portAuthorized = true;
    return s;
}
static ConnectionState session(UInt16 peer = 7, UInt16 base = 100, UInt32 window = 64)
{
    auto s = connected();
    s.ba[0].peer = peer;
    s.ba[0].tid = 0;
    s.ba[0].window = window;
    s.ba[0].startValid = true;
    s.ba[0].startSeq = base;
    return s;
}
// 合成批次：只填 reorder 关心的字段，payload 内容可校验。
static RXBatch synthetic(UInt16 peer, UInt16 seq, const UInt8 *payload, UInt32 bytes, UInt32 subframes = 1, UInt32 keyEpoch = 0)
{
    RXBatch b;
    b.reset();
    b.peer = peer;
    b.sequence = seq;
    b.tid = 0;
    b.count = subframes;
    b.used = bytes;
    b.rxKeyEpoch = keyEpoch;
    assert(subframes && subframes <= kRXSubframes);
    const UInt32 per = bytes / subframes;
    for (UInt32 i = 0; i < subframes; ++i) {
        b.offsets[i] = static_cast<UInt16>(i * per);
        b.lengths[i] = static_cast<UInt16>(i + 1 == subframes ? bytes - per * i : per);
    }
    for (UInt32 i = 0; i < bytes; ++i)
        b.data[i] = payload ? payload[i] : static_cast<UInt8>(i);
    for (UInt32 i = 0; i < 300; ++i)
        b.descriptor[i] = static_cast<UInt8>(i * 7 + seq);
    b.descriptor[240] = 0;
    for (UInt32 i = 0; i < 24; ++i)
        b.nativeHeader[i] = static_cast<UInt8>(0xa0 + i);
    b.nativeHeaderValid = true;
    return b;
}
struct Heap {
    unsigned allocations = 0;
    UInt64 destroyedBytes = 0;
    RXReorderEntry *clone(const RXBatch &b)
    {
        const UInt32 bytes = rxReorderEntryBytes(b.count, b.used);
        auto *entry = static_cast<RXReorderEntry *>(malloc(bytes));
        if (!entry)
            return nullptr;
        memset(entry, 0, bytes);
        if (!rxReorderPack(*entry, b)) {
            free(entry);
            return nullptr;
        }
        ++allocations;
        return entry;
    }
    void destroy(RXReorderEntry *entry, UInt32 bytes)
    {
        // 擦除契约：reorder 在调用 destroy 前必须清零整个变长条目，并把
        // 该次分配的真实字节数一并交出（擦除后无法再从条目推导）。
        assert(bytes >= rxReorderEntryBytes(0, 0));
        for (UInt32 i = 0; i < bytes; ++i)
            assert(reinterpret_cast<const UInt8 *>(entry)[i] == 0);
        destroyedBytes += bytes;
        --allocations;
        free(entry);
    }
};
static void compactStorageIsBilledByActualPayload()
{
    auto s = session();
    RXReorder q;
    Heap heap;
    std::vector<UInt16> delivered;
    std::vector<UInt32> deliveredCount;
    UInt64 payloadBytes = 0;
    auto release = [&](const RXFrames &f) {
        delivered.push_back(f.sequence);
        deliveredCount.push_back(f.count);
        assert(f.descriptor[240] == 0);
        payloadBytes += f.lengths[f.count - 1] + f.offsets[f.count - 1];
    };
    // 事件 0：SSN 到达，立即可交付。
    auto b = synthetic(7, 100, nullptr, 40);
    q.receive(s, b, 0, [&](const RXBatch &x) { return heap.clone(x); }, release, [&](RXReorderEntry *e, UInt32 n) { heap.destroy(e, n); });
    assert(delivered.size() == 1 && q.held == 0 && heap.allocations == 0);
    // 事件 2：空洞，进入保存路径。
    b = synthetic(7, 102, nullptr, 40);
    q.receive(s, b, 4, [&](const RXBatch &x) { return heap.clone(x); }, release, [&](RXReorderEntry *e, UInt32 n) { heap.destroy(e, n); });
    assert(q.held == 1 && heap.allocations == 1);
    const UInt32 entryBytes = rxReorderEntryBytes(1, 40);
    assert(q.heldBytes == entryBytes && q.peakHeldBytes == entryBytes);
    assert(q.copiedBytes == 40);
    // 固定尺寸 RXBatch 约 16.6 KB；紧凑条目只占其极小一部分。
    assert(entryBytes * 32 < sizeof(RXBatch));
    assert(q.sessions[0].bytes == entryBytes && q.sessions[0].pending == 1);
    // 事件 1 补齐：按序交付 101、102，占用归零。
    b = synthetic(7, 101, nullptr, 40);
    q.receive(s, b, 9, [&](const RXBatch &x) { return heap.clone(x); }, release, [&](RXReorderEntry *e, UInt32 n) { heap.destroy(e, n); });
    assert((delivered == std::vector<UInt16> { 100, 101, 102 }));
    assert(!q.held && !q.heldBytes && !q.sessions[0].bytes && !heap.allocations);
    // 只有真正入队的 102 被复制（101 是立即交付路径，不产生副本）。
    assert(q.copiedBytes == 40 && payloadBytes == 120);
    // 保留时长：102 在 4 ms 入队、9 ms 交付。
    assert(q.maxHoldMs == 5);
    // DELBA 之后重新使用同一会话不会泄漏。
    s.ba[0].window = 0;
    q.poll(s, 20, release, [&](RXReorderEntry *e, UInt32 n) { heap.destroy(e, n); });
    assert(!q.held && !q.heldBytes);
}
static void packPreservesFrameViewAndRejectsInvalidGeometry()
{
    // 几何校验必须 fail-closed，任何非法形状都不能登记槽位。
    RXBatch bad;
    bad.reset();
    auto bytes = rxReorderEntryBytes(1, 16);
    auto *raw = static_cast<RXReorderEntry *>(malloc(bytes));
    assert(raw);
    memset(raw, 0, bytes);
    assert(!rxReorderPack(*raw, bad)); // count == 0
    bad.count = kRXSubframes + 1;
    assert(!rxReorderPack(*raw, bad));
    bad.count = 1;
    bad.used = kRXBatchBytes + 1;
    assert(!rxReorderPack(*raw, bad));
    bad.used = 50;
    bad.offsets[0] = 0;
    bad.lengths[0] = 100; // 子帧越界
    assert(!rxReorderPack(*raw, bad));
    free(raw);

    // 合法批次：offsets/lengths/payload/descriptor/native header 原样保留。
    UInt8 payload[96];
    for (UInt32 i = 0; i < sizeof(payload); ++i)
        payload[i] = static_cast<UInt8>(0x40 + i);
    auto b = synthetic(9, 321, payload, sizeof(payload), 3, 7);
    const UInt32 need = rxReorderEntryBytes(b.count, b.used);
    auto *entry = static_cast<RXReorderEntry *>(malloc(need));
    assert(entry);
    memset(entry, 0, need);
    assert(rxReorderPack(*entry, b));
    assert(entry->allocBytes == need && entry->count == 3 && entry->used == sizeof(payload));
    assert(entry->peer == 9 && entry->sequence == 321 && entry->rxKeyEpoch == 7);
    const RXFrames f = RXReorder::framesOf(*entry);
    assert(f.count == 3 && f.peer == 9 && f.sequence == 321 && f.rxKeyEpoch == 7);
    assert(f.nativeHeaderValid && !memcmp(f.nativeHeader, b.nativeHeader, 24));
    assert(!memcmp(f.descriptor, b.descriptor, 300));
    assert(!memcmp(f.data, payload, sizeof(payload)));
    for (UInt32 i = 0; i < 3; ++i) {
        assert(f.offsets[i] == b.offsets[i]);
        assert(f.lengths[i] == b.lengths[i]);
    }
    free(entry);
}
static void orderingSemanticsSurviveCompactStorage()
{
    auto s = session(7, 100, 64);
    RXReorder q;
    Heap heap;
    std::vector<UInt16> delivered;
    auto release = [&](const RXFrames &f) { delivered.push_back(f.sequence); };
    auto clone = [&](const RXBatch &x) { return heap.clone(x); };
    auto destroy = [&](RXReorderEntry *e, UInt32 n) { heap.destroy(e, n); };
    auto send = [&](UInt16 seq, UInt64 now) {
        auto b = synthetic(7, seq, nullptr, 24);
        q.receive(s, b, now, clone, release, destroy);
    };
    send(100, 0);            // 头，立即交付
    send(102, 1);            // 空洞
    send(104, 2);            // 空洞
    assert(delivered.size() == 1 && q.held == 2);
    send(104, 3);            // 重复帧
    assert(q.duplicates == 1 && q.held == 2);
    send(50, 4);             // 迟到：落后 2048 以上
    assert(q.late == 1 && q.held == 2);
    send(101, 5);            // 补齐 101/102
    assert((delivered == std::vector<UInt16> { 100, 101, 102 }) && q.held == 1);
    // gapSince 从 102 入队（now=1）起算，105 ms 时触发空洞超时：跳过缺失
    // 的 103，按序交付 104。
    q.poll(s, 105, release, destroy);
    assert((delivered == std::vector<UInt16> { 100, 101, 102, 104 }));
    assert(!q.held && q.timeouts == 1);
    // DELBA 排空剩余条目后忘记会话；无泄漏。
    send(107, 107);
    assert(q.held == 1);
    s.ba[0].window = 0;
    q.poll(s, 108, release, destroy);
    assert(delivered.back() == 107 && !q.held && !q.heldBytes && !heap.allocations);
    q.reset(destroy);
    assert(!q.held && !q.heldBytes && !heap.allocations);
}
static void productionBatchRoundTripsThroughCompactEntry()
{
    // 真实 appendRXBatch 组装的批次也必须能压缩并按序交付。
    auto s = session(7, 200, 64);
    RXReorder q;
    Heap heap;
    unsigned delivered = 0;
    auto release = [&](const RXFrames &f) {
        ++delivered;
        assert(f.count >= 1 && f.offsets[0] == 0);
        assert(f.lengths[0] >= 14);
    };
    auto clone = [&](const RXBatch &x) { return heap.clone(x); };
    auto destroy = [&](RXReorderEntry *e, UInt32 n) { heap.destroy(e, n); };
    UInt8 d[2048];
    memset(d, 0, sizeof(d));
    htcWriteLE32(d + 4, 0x80000000);
    htcWriteLE32(d + 24, 18);
    htcWriteLE32(d + 32, 2 << 8);
    htcWriteLE32(d + 56, 0xc000);
    memcpy(d + 300, s.local, 6);
    memcpy(d + 306, s.bssid, 6);
    d[312] = 8;
    d[314] = 0x45;
    UInt8 *h = d + 236;
    h[0] = 0x88;
    h[1] = 2;
    memcpy(h + 4, s.local, 6);
    memcpy(h + 10, s.bssid, 6);
    htcWriteLE16(h + 22, static_cast<UInt16>(202 << 4));
    h[31] = 0x20;
    RXBatch b;
    assert(appendRXBatch(s, b, d, sizeof(d), 1, 7));
    const UInt32 used = b.used;
    q.receive(s, b, 0, clone, release, destroy);
    assert(q.held == 1 && q.copiedBytes == used);
    b.reset();
    htcWriteLE16(d + 258, static_cast<UInt16>(200 << 4));
    assert(appendRXBatch(s, b, d, sizeof(d), 1, 7));
    q.receive(s, b, 1, clone, release, destroy);
    assert(delivered == 1 && q.held == 1); // 200 交付；空缺的 201 挡住 202
    b.reset();
    htcWriteLE16(d + 258, static_cast<UInt16>(201 << 4));
    assert(appendRXBatch(s, b, d, sizeof(d), 1, 7));
    q.receive(s, b, 2, clone, release, destroy);
    assert(delivered == 3);
    assert(!q.held && !q.heldBytes);
    assert(!heap.allocations);
}
int main()
{
    compactStorageIsBilledByActualPayload();
    packPreservesFrameViewAndRejectsInvalidGeometry();
    orderingSemanticsSurviveCompactStorage();
    productionBatchRoundTripsThroughCompactEntry();
    return 0;
}
