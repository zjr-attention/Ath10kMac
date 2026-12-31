// P1-05：reorder 全局字节预算与 per-BA-session 公平配额回归。
// 覆盖：内存上界（heldBytes <= kReorderBudgetBytes）、单会话配额不会吃光
// 全局预算、超限只丢当前帧（Allocation）、交付/重置后占用归零、保留时长统计。
#include <cassert>
#include <cstdlib>
#include <cstring>
#include "Ath10kRX.hpp"
using namespace Ath10k;
static constexpr UInt32 kSessions = 8;
static constexpr UInt32 kPayload = 8192;
static ConnectionState multiSession()
{
    ConnectionState s;
    s.stage = LinkStage::Connected;
    s.peerCount = kSessions;
    const UInt8 local[] = { 2, 1, 2, 3, 4, 5 }, ap[] = { 2, 6, 7, 8, 9, 10 };
    memcpy(s.local, local, 6);
    memcpy(s.bssid, ap, 6);
    s.portAuthorized = true;
    for (UInt32 i = 0; i < kSessions; ++i) {
        const UInt16 peer = static_cast<UInt16>(7 + i);
        s.peerIDs[peer >> 3] |= static_cast<UInt8>(1u << (peer & 7));
        s.ba[i].peer = peer;
        s.ba[i].tid = 0;
        s.ba[i].window = 64;
        s.ba[i].startValid = true;
        s.ba[i].startSeq = 1000;
    }
    return s;
}
static RXBatch heldBatch(UInt16 peer, UInt16 seq, UInt32 bytes)
{
    RXBatch b;
    b.reset();
    b.peer = peer;
    b.sequence = seq;
    b.tid = 0;
    b.count = 1;
    b.used = bytes;
    b.offsets[0] = 0;
    b.lengths[0] = static_cast<UInt16>(bytes);
    for (UInt32 i = 0; i < bytes; ++i)
        b.data[i] = 0x5a;
    b.descriptor[240] = 0;
    return b;
}
struct Alloc {
    unsigned live = 0;
    UInt64 freedBytes = 0;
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
        ++live;
        return entry;
    }
    void destroy(RXReorderEntry *entry, UInt32 bytes)
    {
        for (UInt32 i = 0; i < bytes; ++i)
            assert(reinterpret_cast<const UInt8 *>(entry)[i] == 0);
        freedBytes += bytes;
        --live;
        free(entry);
    }
};
static UInt32 sessionBytesTotal(const RXReorder &q)
{
    UInt32 sum = 0;
    for (const auto &session : q.sessions)
        sum += session.bytes;
    return sum;
}
static void globalBudgetIsBounded()
{
    auto s = multiSession();
    RXReorder q;
    Alloc alloc;
    unsigned released = 0;
    auto clone = [&](const RXBatch &b) { return alloc.clone(b); };
    auto release = [&](const RXFrames &) { ++released; };
    auto destroy = [&](RXReorderEntry *e, UInt32 n) { alloc.destroy(e, n); };
    const UInt32 cost = rxReorderEntryBytes(1, kPayload);
    assert(cost > kPayload && cost < kPayload + 1024);
    UInt32 accepted = 0;
    for (UInt32 i = 0; i < kSessions; ++i) {
        const UInt16 peer = static_cast<UInt16>(7 + i);
        for (UInt32 n = 2; n < 64; ++n) {
            auto b = heldBatch(peer, static_cast<UInt16>(1000 + n), kPayload);
            const UInt32 rejectedBefore = q.overflow + q.sessionOverflow;
            q.receive(s, b, 1000, clone, release, destroy);
            if (q.overflow + q.sessionOverflow == rejectedBefore)
                ++accepted;
            assert(q.heldBytes <= kReorderBudgetBytes);
            assert(q.sessions[i].bytes <= kReorderSessionBudgetBytes);
            assert(q.held == accepted);
            assert(q.heldBytes == accepted * cost);
            assert(sessionBytesTotal(q) == q.heldBytes);
        }
    }
    assert(q.overflow > 0);         // 全局预算必须生效
    assert(q.sessionOverflow > 0);  // 单会话配额必须生效
    assert(q.held == accepted && accepted * cost <= kReorderBudgetBytes);
    assert(q.peakHeldBytes >= q.heldBytes && q.peakHeldBytes <= kReorderBudgetBytes);
    assert(q.heldBytes + cost > kReorderBudgetBytes); // 预算确实被打满
    assert(s.rxReasons[ConnectionState::Allocation] == q.overflow + q.sessionOverflow);
    assert(!released && alloc.live == accepted);
    q.reset(destroy);
    assert(!q.held && !q.heldBytes && !sessionBytesTotal(q));
    assert(!alloc.live);
    assert(alloc.freedBytes == accepted * static_cast<UInt64>(cost));
}
static void sessionQuotaKeepsOtherSessionsProgressing()
{
    auto s = multiSession();
    RXReorder q;
    Alloc alloc;
    unsigned released = 0;
    auto clone = [&](const RXBatch &b) { return alloc.clone(b); };
    auto release = [&](const RXFrames &) { ++released; };
    auto destroy = [&](RXReorderEntry *e, UInt32 n) { alloc.destroy(e, n); };
    const UInt32 cost = rxReorderEntryBytes(1, kPayload);
    for (UInt32 n = 2; n < 64; ++n) {
        auto b = heldBatch(7, static_cast<UInt16>(1000 + n), kPayload);
        q.receive(s, b, 1000, clone, release, destroy);
    }
    assert(q.sessionOverflow > 0 && !q.overflow);
    const UInt32 greedy = q.sessions[0].bytes;
    assert(greedy <= kReorderSessionBudgetBytes);
    assert(greedy + cost > kReorderSessionBudgetBytes);
    assert(q.sessions[0].pending == greedy / cost);
    // 单个会话吃满配额后，其他会话仍然可以入队（公平性）。
    for (UInt32 i = 1; i < 4; ++i) {
        auto b = heldBatch(static_cast<UInt16>(7 + i), 1002, kPayload);
        q.receive(s, b, 1000, clone, release, destroy);
    }
    for (UInt32 i = 1; i < 4; ++i)
        assert(q.sessions[i].pending == 1 && q.sessions[i].bytes == cost);
    assert(q.overflow == 0);
    assert(q.held == q.sessions[0].pending + 3);
    assert(q.heldBytes == greedy + 3 * cost);
    // 交付最老会话的空洞（1000、1001）后，它按序排空并归还全部配额。
    const UInt32 greedyPending = q.sessions[0].pending;
    auto oldest = heldBatch(7, 1000, kPayload);
    q.receive(s, oldest, 1500, clone, release, destroy);
    oldest = heldBatch(7, 1001, kPayload);
    q.receive(s, oldest, 1500, clone, release, destroy);
    assert(!q.sessions[0].pending && !q.sessions[0].bytes);
    assert(q.held == 3 && q.heldBytes == 3 * cost);
    assert(released == greedyPending + 2);
    assert(q.maxHoldMs == 500); // 1000 ms 入队、1500 ms 交付
    // 其余会话不受影响，重置后完全释放。
    for (UInt32 i = 1; i < 4; ++i)
        assert(q.sessions[i].pending == 1);
    q.reset(destroy);
    assert(!q.held && !q.heldBytes && !sessionBytesTotal(q) && !alloc.live);
}
int main()
{
    static_assert(kReorderSessionBudgetBytes * 4 == kReorderBudgetBytes, "quota must keep at least four sessions alive");
    static_assert(kReorderSessionBudgetBytes < kReorderBudgetBytes, "a single session cannot own the global budget");
    globalBudgetIsBounded();
    sessionQuotaKeepsOtherSessionsProgressing();
    return 0;
}
