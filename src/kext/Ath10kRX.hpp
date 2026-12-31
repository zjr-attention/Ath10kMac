#pragma once
#include "Ath10kConnection.hpp"

namespace Ath10k {
static constexpr UInt32 kRXAssemblyBytes = 16384 + 300, kRXBatchBytes = 16384, kRXSubframes = 192;
// 重排序队列按字节预算限流：对端可以通过制造序列号空洞长期占用队列，
// 因此全局上限固定为约 1 MB。计费单位是紧凑条目的实际分配字节数
// （metadata + offsets/lengths + 实际 payload），不再是固定 16.6 KB 的 RXBatch。
static constexpr UInt32 kReorderBudgetBytes = 1u << 20;
// 单个 BA 会话最多占用全局预算的 1/4，保证至少 4 个会话可同时推进，
// 一个会话无法把全局预算吃光（公平配额）。64 个窗口槽位 × 4 KB 典型
// A-MSDU 约 256 KB，与配额同量级，因此正常单会话乱序不会被提前丢弃。
static constexpr UInt32 kReorderSessionBudgetBytes = kReorderBudgetBytes / 4;
static_assert(kReorderSessionBudgetBytes >= 8 * kRXBatchBytes, "per-session reorder quota must hold several full batches");
static_assert(kReorderSessionBudgetBytes <= kReorderBudgetBytes, "per-session quota cannot exceed the global budget");
inline const char *rxDropName(ConnectionState::RxDrop reason)
{
    const char *names[] = { "status", "integrity", "length", "peer", "decap", "aggregate",
                            "security", "replay", "key", "plaintext", "allocation", "port", "eapol",
                            "fragment", "duplicate", "firmware-discard" };
    return static_cast<UInt32>(reason) < static_cast<UInt32>(ConnectionState::DropCount) ? names[static_cast<UInt32>(reason)] : "unknown";
}
inline void rxDrop(ConnectionState &s, ConnectionState::RxDrop reason)
{
    ++s.rxDropped;
    ++s.rxReasons[reason];
    s.rxLastReason = reason;
    ATH10K_LOG_WARN_RL("rx", 256, "drop reason=%s dropped=%u stage=%u security=%u channel=%u",
                       rxDropName(reason), s.rxDropped, static_cast<UInt32>(s.stage), s.securityPhase,
                       s.operatingChannel);
}
// All MSDUs in one MPDU are validated before the first one is delivered.
// Compact storage avoids a 192*1514 array on the kernel stack.
struct RXBatch {
    UInt8 descriptor[300] {}, data[kRXBatchBytes] {};
    UInt16 offsets[kRXSubframes] {}, lengths[kRXSubframes] {}, peer = 0, sequence = 0;
    UInt8 nativeHeader[24] {};
    bool nativeHeaderValid = false;
    UInt32 count = 0, used = 0, rxKeyEpoch = 0;
    UInt8 tid = 16;
    bool failed = false, fragment = false, transactional = false;
    UInt32 stagedDrops[ConnectionState::DropCount] {};
    void wipe()
    {
        if (used <= sizeof(data) && used)
            AthSecurity::wipe(data, used);
        AthSecurity::wipe(descriptor, sizeof(descriptor));
        AthSecurity::wipe(offsets, sizeof(offsets));
        AthSecurity::wipe(lengths, sizeof(lengths));
        AthSecurity::wipe(nativeHeader, sizeof(nativeHeader));
        peer = sequence = 0;
        rxKeyEpoch = 0;
        reset();
    }
    void commitDiagnostics(ConnectionState &s)
    {
        for (UInt32 reason = 0; reason < ConnectionState::DropCount; ++reason)
            for (UInt32 n = 0; n < stagedDrops[reason]; ++n)
                rxDrop(s, static_cast<ConnectionState::RxDrop>(reason));
        for (auto &stagedDropCount : stagedDrops)
            stagedDropCount = 0;
        transactional = false;
    }
    void reset()
    {
        count = used = 0;
        failed = fragment = transactional = false;
        for (auto &stagedDropCount : stagedDrops)
            stagedDropCount = 0;
        nativeHeaderValid = false;
        tid = 16;
    }
};
inline void rxBatchDrop(ConnectionState &s, RXBatch &b, ConnectionState::RxDrop reason)
{
    if (b.transactional)
        ++b.stagedDrops[reason];
    else
        rxDrop(s, reason);
}
// 交付视图：一个已完成验证、可按序交付的批次。既可指向调用栈上的 RXBatch
// （立即交付），也可指向 reorder 中的紧凑条目（顺序到达后交付）。视图只
// 借用指针，生命周期由调用者保证，避免为了统一交付路径而复制整块 payload。
struct RXFrames {
    const UInt8 *descriptor = nullptr;
    const UInt8 *data = nullptr;
    const UInt16 *offsets = nullptr;
    const UInt16 *lengths = nullptr;
    const UInt8 *nativeHeader = nullptr;
    UInt32 count = 0, rxKeyEpoch = 0;
    UInt16 peer = 0, sequence = 0;
    bool nativeHeaderValid = false;
};
inline RXFrames rxBatchFrames(const RXBatch &b)
{
    RXFrames f;
    f.descriptor = b.descriptor;
    f.data = b.data;
    f.offsets = b.offsets;
    f.lengths = b.lengths;
    f.nativeHeader = b.nativeHeader;
    f.count = b.count;
    f.rxKeyEpoch = b.rxKeyEpoch;
    f.peer = b.peer;
    f.sequence = b.sequence;
    f.nativeHeaderValid = b.nativeHeaderValid;
    return f;
}
// 802.11 fragmentation is separate from DMA buffer chaining. A station only
// accepts unicast fragments from its AP. CCMP fragments must have consecutive
// PNs; no PN is committed until the complete MSDU passes normal RX validation.
struct RXDefrag {
    struct Entry {
        UInt8 bytes[2048] {}, identity[24] {};
        UInt32 used = 0;
        UInt16 sequence = 0, peer = 0;
        UInt8 next = 0, key = 0, header = 24, mode = 0;
        UInt64 pn = 0, since = 0;
        UInt16 offset[16] {}, length[16] {}, moreMask = 0, qosControl = 0;
        UInt64 fragmentPN[16] {};
        UInt32 securityGeneration = 0, rxKeyEpoch = 0, peerGeneration = 0;
        UInt8 htControl[16][4] {};
        bool active = false, encrypted = false;
    } entries[17] {};
    UInt32 completed = 0, waiting = 0, rejected = 0, timeouts = 0, duplicates = 0;
    // One HTT RX completion is a transaction boundary. Defrag may consume a
    // fragment before the DMA refill/index is committed, so keep the affected
    // TID entry and its counters private until the caller commits that RX slot.
    Entry pendingEntry {};
    UInt32 pendingCompleted = 0, pendingWaiting = 0, pendingRejected = 0;
    UInt32 pendingTimeouts = 0, pendingDuplicates = 0, pendingDrops = 0;
    UInt8 pendingTID = 0;
    bool transactionActive = false, pendingEntryValid = false;
    static void clearEntry(Entry &entry)
    {
        AthSecurity::wipe(&entry, sizeof(entry));
    }
    static void invalidateStalePeerEntry(Entry &entry, UInt16 peer, UInt32 generation)
    {
        if (entry.active && (entry.peer != peer || entry.peerGeneration != generation))
            clearEntry(entry);
    }
    void syncPeerIdentityGenerations(const ConnectionState &s)
    {
        // Wipe only fragment entries whose own peer identity changed. Do not
        // reset unrelated TIDs merely because another firmware peer changed.
        for (auto &entry : entries)
            if (entry.active && entry.peerGeneration != peerIdentityGeneration(s, entry.peer))
                clearEntry(entry);
        if (transactionActive && pendingEntryValid && pendingEntry.active &&
            pendingEntry.peerGeneration != peerIdentityGeneration(s, pendingEntry.peer))
            clearEntry(pendingEntry);
    }
    void beginTransaction()
    {
        clearEntry(pendingEntry);
        transactionActive = true;
        pendingEntryValid = false;
        pendingCompleted = pendingWaiting = pendingRejected = 0;
        pendingTimeouts = pendingDuplicates = pendingDrops = 0;
    }
    void cancelTransaction()
    {
        transactionActive = false;
        pendingEntryValid = false;
        pendingCompleted = pendingWaiting = pendingRejected = 0;
        pendingTimeouts = pendingDuplicates = pendingDrops = 0;
        clearEntry(pendingEntry);
    }
    void commitTransaction(ConnectionState &s)
    {
        if (!transactionActive)
            return;
        if (pendingEntryValid)
            entries[pendingTID] = pendingEntry;
        completed += pendingCompleted;
        waiting += pendingWaiting;
        rejected += pendingRejected;
        timeouts += pendingTimeouts;
        duplicates += pendingDuplicates;
        for (UInt32 n = 0; n < pendingDrops; ++n)
            rxDrop(s, ConnectionState::Fragment);
        cancelTransaction();
    }
    void reset()
    {
        for (auto &e : entries)
            clearEntry(e);
        cancelTransaction();
    }
    void poll(UInt64 now)
    {
        for (auto &e : entries)
            if (e.active && now - e.since >= 1000) {
                clearEntry(e);
                ++timeouts;
            }
    }
    // Return 1: complete (output descriptor+native payload), 0: waiting,
    // -1: rejected. Raw MPDUs retain FCS and CCMP header/MIC; NWIFI does not.
    int receive(ConnectionState &s, const UInt8 *d, UInt32 available, UInt16 peer,
                UInt16 indicated, UInt64 now, UInt8 *out, UInt32 &outBytes)
    {
        auto addRejected = [&]() { if (transactionActive) ++pendingRejected; else ++rejected; };
        auto addTimeout = [&]() { if (transactionActive) ++pendingTimeouts; else ++timeouts; };
        auto addDuplicate = [&]() { if (transactionActive) ++pendingDuplicates; else ++duplicates; };
        auto addWaiting = [&]() { if (transactionActive) ++pendingWaiting; else ++waiting; };
        auto addCompleted = [&]() { if (transactionActive) ++pendingCompleted; else ++completed; };
        auto noteDrop = [&]() { if (transactionActive) ++pendingDrops; else rxDrop(s, ConnectionState::Fragment); };
        auto fail = [&]() { addRejected(); noteDrop(); return -1; };
        if (!d || available < 324)
            return fail();
        const UInt32 mode = (connLE32(d + 32) >> 8) & 3, length = indicated ? indicated : (connLE32(d + 24) & 0x3fff);
        if ((mode != 0 && mode != 1) || length > available - 300 || length < 24)
            return fail();
        const UInt8 *p = d + 300;
        const UInt16 fc = htcReadLE16(p), sc = htcReadLE16(p + 22);
        const bool qos = (fc & 0x80) != 0, more = (fc & 0x400) != 0, encrypted = (fc & 0x4000) != 0;
        const UInt8 fragment = sc & 15, tid = qos ? (d[260] & 15) : 16;
        if (transactionActive) {
            if (!pendingEntryValid) {
                pendingTID = tid;
                pendingEntry = entries[tid];
                pendingEntryValid = true;
            } else if (pendingTID != tid) {
                return fail();
            }
        }
        auto &e = transactionActive ? pendingEntry : entries[tid];
        const UInt32 currentPeerGeneration = peerIdentityGeneration(s, peer);
        // A peer ID may be unmapped and reused while a fragment is resident.
        // Invalidate only this TID's entry when its own peer epoch changes.
        invalidateStalePeerEntry(e, peer, currentPeerGeneration);
        UInt32 header = qos ? 26 : 24;
        if (mode == 1 && qos) {
            // Only fragment zero contains LLC. Remember that layout for all
            // continuations: their payload may itself begin with AA AA 03.
            if (fragment) {
                if (!e.active || e.mode != mode)
                    return fail();
                header = e.header;
            } else if (length >= 32 && p[24] == 0xaa && p[25] == 0xaa && p[26] == 3)
                header = 24;
            else if (length < 34 || p[24] != d[260] || p[25] != d[261] || p[26] != 0xaa || p[27] != 0xaa || p[28] != 3)
                return fail();
        }
        const UInt32 rawHeader = header + ((mode == 0 && qos && (fc & 0x8000)) ? 4 : 0);
        if ((fc & 0x030c) != 0x0208 || (p[4] & 1) || !sameMAC(p + 4, s.local) || !sameMAC(p + 10, s.bssid) || !mappedPeer(s, peer) || length < header || (qos && (d[260] & 0x80)))
            return fail();
        if (e.active && now - e.since >= 1000) {
            clearEntry(e);
            addTimeout();
        }
        const UInt32 info = connLE32(d + 12), attention = connLE32(d + 4);
        const UInt32 bad = (1u << 3) | (1u << 4) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 13) | (1u << 16) | (1u << 17) | (1u << 24) | (1u << 27) | (1u << 28) | (1u << 29) | (1u << 30);
        if (!(attention & 0x80000000u) || (attention & bad)) {
            clearEntry(e);
            return fail();
        }
        const UInt64 pn = UInt64(connLE32(d + 16)) | (UInt64(htcReadLE16(d + 20)) << 32);
        const UInt8 *iv = d + 236 + (qos ? ((fc & 0x8000) ? 32 : 28) : 24);
        const UInt8 key = iv[3] >> 6;
        if (s.secure && (!encrypted || !(info & (1u << 13)) || (info >> 28) != 6 || s.securityPhase < 3 || key || !(iv[3] & 0x20) || !pn || pn <= s.pairPN[tid]))
            return fail();
        if (!s.secure && encrypted)
            return fail();
        const UInt32 skip = rawHeader + (mode == 0 && encrypted ? 8 : 0), trim = mode == 0 ? (encrypted ? 12 : 4) : 0;
        if (length < skip + trim)
            return fail();
        const UInt32 body = length - skip - trim;
        const UInt16 qosControl = qos ? htcReadLE16(d + 260) : 0;
        auto identityMatches = [&]() {
            if (e.peer != peer || e.peerGeneration != currentPeerGeneration || e.key != key || e.encrypted != encrypted || e.header != header || e.mode != mode || e.securityGeneration != s.securityGeneration || e.rxKeyEpoch != s.rxKeyEpoch || e.qosControl != qosControl || ((fc ^ htcReadLE16(e.identity)) & 0xc3ff))
                return false;
            for (UInt32 i = 4; i < 22; ++i)
                if (p[i] != e.identity[i])
                    return false;
            if (mode == 1 && header == 26 && (p[24] != e.bytes[324] || p[25] != e.bytes[325]))
                return false;
            return true;
        };
        // Retry of an already accepted fragment does not append data, advance
        // PN, restart fragment zero, or extend the reassembly deadline. Hardware
        // integrity/cipher and the committed replay counter were checked above.
        if (e.active && e.sequence == (sc >> 4) && fragment < e.next) {
            if (!(fc & 0x800) || !identityMatches() || body != e.length[fragment] || more != bool(e.moreMask & (1u << fragment)) || (s.secure && pn != e.fragmentPN[fragment])) {
                clearEntry(e);
                return fail();
            }
            if (mode == 0 && qos && (fc & 0x8000))
                for (UInt32 i = 0; i < 4; ++i)
                    if (p[26 + i] != e.htControl[fragment][i]) {
                        clearEntry(e);
                        return fail();
                    }
            for (UInt32 i = 0; i < body; ++i)
                if (p[skip + i] != e.bytes[e.offset[fragment] + i]) {
                    clearEntry(e);
                    return fail();
                }
            addDuplicate();
            return 0;
        }
        if (!fragment) {
            clearEntry(e);
            e.used = 300 + header;
            e.sequence = sc >> 4;
            e.peer = peer;
            e.next = 0;
            e.key = key;
            e.encrypted = encrypted;
            e.since = now;
            e.securityGeneration = s.securityGeneration;
            e.rxKeyEpoch = s.rxKeyEpoch;
            e.peerGeneration = currentPeerGeneration;
            e.qosControl = qosControl;
            e.moreMask = 0;
            e.header = static_cast<UInt8>(header);
            e.mode = static_cast<UInt8>(mode);
            for (UInt32 i = 0; i < 300; ++i)
                e.bytes[i] = d[i];
            for (UInt32 i = 0; i < header; ++i)
                e.bytes[300 + i] = p[i];
            for (UInt32 i = 0; i < 24; ++i)
                e.identity[i] = p[i];
        } else if (!e.active || e.sequence != (sc >> 4) || e.next != fragment || !identityMatches() || (s.secure && pn != e.pn + 1)) {
            clearEntry(e);
            return fail();
        } else {
            // DA, transmitter and SA must remain identical across fragments.
            for (UInt32 i = 4; i < 22; ++i)
                if (p[i] != e.identity[i]) {
                    clearEntry(e);
                    return fail();
                }
        }
        if (body > sizeof(e.bytes) - e.used || (more && fragment == 15)) {
            clearEntry(e);
            return fail();
        }
        e.offset[fragment] = UInt16(e.used);
        e.length[fragment] = UInt16(body);
        e.fragmentPN[fragment] = pn;
        // HT Control may change on each new MPDU; a Retry must match the
        // control bytes of that particular accepted fragment.
        for (UInt32 i = 0; i < 4; ++i)
            e.htControl[fragment][i] = mode == 0 && qos && (fc & 0x8000) ? p[26 + i] : 0;
        if (more)
            e.moreMask |= UInt16(1u << fragment);
        for (UInt32 i = 0; i < body; ++i)
            e.bytes[e.used + i] = p[skip + i];
        e.used += body;
        e.pn = pn;
        e.next = fragment + 1;
        e.active = more;
        if (more) {
            addWaiting();
            return 0;
        }
        // Canonical native WiFi descriptor, with final PN and cleared fragment bits.
        htcWriteLE16(e.bytes + 300, static_cast<UInt16>(fc & ~(0x400u | 0x8000u)));
        htcWriteLE16(e.bytes + 322, static_cast<UInt16>(sc & ~15u));
        htcWriteLE16(e.bytes + 236, static_cast<UInt16>(htcReadLE16(e.bytes + 236) & ~0x400u));
        htcWriteLE16(e.bytes + 258, static_cast<UInt16>(sc & ~15u));
        htcWriteLE32(e.bytes + 16, static_cast<UInt32>(pn));
        htcWriteLE16(e.bytes + 20, static_cast<UInt16>(pn >> 32));
        htcWriteLE32(e.bytes + 24, e.used - 300);
        htcWriteLE32(e.bytes + 32, 1u << 8);
        htcWriteLE32(e.bytes + 56, 0xc000);
        e.bytes[10] = 0;
        for (UInt32 i = 0; i < e.used; ++i)
            out[i] = e.bytes[i];
        outBytes = e.used;
        if (fragment || more)
            addCompleted();
        return 1;
    }
};
inline bool normalizeRawRX(const UInt8 *d, UInt32 available, UInt16 indicated, UInt8 *out, UInt32 &outBytes)
{
    if (!d || !out || available < 324)
        return false;
    const UInt32 length = indicated ? indicated : (connLE32(d + 24) & 0x3fff);
    const UInt8 *p = d + 300;
    const UInt16 fc = htcReadLE16(p);
    const bool qos = (fc & 0x80) != 0, encrypted = (fc & 0x4000) != 0;
    const UInt32 nativeHeader = qos ? 26 : 24, rawHeader = nativeHeader + ((qos && (fc & 0x8000)) ? 4 : 0);
    const UInt32 skip = rawHeader + (encrypted ? 8 : 0), trim = encrypted ? 12 : 4;
    if (length > available - 300 || length < skip + trim || (fc & 0x400) || (htcReadLE16(p + 22) & 15))
        return false;
    if (encrypted && ((connLE32(d + 12) >> 28) != 6 || !(connLE32(d + 12) & (1u << 13))))
        return false;
    const UInt32 body = length - skip - trim;
    if (300 + nativeHeader + body > kRXAssemblyBytes)
        return false;
    for (UInt32 i = 0; i < 300; ++i)
        out[i] = d[i];
    for (UInt32 i = 0; i < nativeHeader; ++i)
        out[300 + i] = p[i];
    htcWriteLE16(out + 300, static_cast<UInt16>(fc & ~0x8000u));
    for (UInt32 i = 0; i < body; ++i)
        out[300 + nativeHeader + i] = p[skip + i];
    htcWriteLE32(out + 24, nativeHeader + body);
    htcWriteLE32(out + 32, 1u << 8);
    outBytes = 300 + nativeHeader + body;
    return true;
}
inline bool appendRXBatch(ConnectionState &s, RXBatch &b, const UInt8 *d, UInt32 available,
                          UInt8 status, UInt16 peer, UInt16 indicated = 0, bool discardFlagSource = false)
{
    if (b.failed)
        return false;
    auto fail = [&](ConnectionState::RxDrop reason) { b.failed = true; rxBatchDrop(s, b, reason); return false; };
    if (!d || available < 301)
        return fail(ConnectionState::Length);
    // HTT RX_PADDR/RX_FRAG parsing maps FW_RX_DESC_INFO0_DISCARD to
    // status 8. It is an intentional firmware recycle, not a malformed RX
    // status; keep it visible without inflating the generic error counter.
    if (status != 1)
        return fail(status == 8 && discardFlagSource ? ConnectionState::FirmwareDiscard : ConnectionState::Status);
    const UInt32 attention = connLE32(d + 4);
    if (attention & ((1u << 27) | (1u << 28)))
        return fail(ConnectionState::Length);
    const UInt32 bad = (1u << 3) | (1u << 4) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 13) | (1u << 16) | (1u << 17) | (1u << 24) | (1u << 29) | (1u << 30);
    if (!(attention & 0x80000000u) || (attention & bad))
        return fail(ConnectionState::Integrity);
    if (!b.count) {
        for (UInt32 i = 0; i < 300; ++i)
            b.descriptor[i] = d[i];
        b.peer = peer;
        b.rxKeyEpoch = s.rxKeyEpoch;
        b.nativeHeaderValid = available >= 324 && ((connLE32(d + 32) >> 8) & 3) == 1;
        for (UInt32 i = 0; i < 24; ++i)
            b.nativeHeader[i] = b.nativeHeaderValid ? d[300 + i] : 0;
        const UInt8 *h = d + 236;
        b.sequence = static_cast<UInt16>(htcReadLE16(h + 22) >> 4);
        b.tid = (h[0] & 0x80) ? (h[24] & 15) : 16;
        if ((h[0] & 0x80) && (h[24] & 0x80) && (connLE32(d + 56) & 0xc000u) != 0xc000u) {
            if (!(connLE32(d + 56) & 0x4000u))
                return fail(ConnectionState::Aggregate);
            const UInt32 header = (htcReadLE16(h) & 0x8000) ? 32 : 28;
            const UInt32 crypto = (connLE32(d + 12) & (1u << 13)) ? 8 : 0;
            const UInt8 rfc[6] = { 0xaa, 0xaa, 3, 0, 0, 0 };
            if (header + crypto + 6 <= 64 && sameMAC(h + header + crypto, rfc))
                return fail(ConnectionState::Aggregate);
        }
    } else {
        if (peer != b.peer)
            return fail(ConnectionState::Peer);
        if (s.secure && b.rxKeyEpoch != s.rxKeyEpoch)
            return fail(ConnectionState::Key);
        // A new FIRST is a different MPDU, not a continuation authorized by
        // this batch. serviceHTTRxOne collects exactly one MPDU through LAST.
        if (connLE32(d + 56) & 0x4000u)
            return fail(ConnectionState::Aggregate);
    }
    // Linux v6.12 rx_desc.h: mpdu_start.encrypted, encrypt_type and PN are
    // valid only on FIRST_MSDU. rx_hdr_status is also complete only there.
    // Continuations may contain zeros or unrelated values in these fields;
    // never interpret them as a new cipher, plaintext or replay. Per-MSDU
    // bounds, DONE, attention errors, payload and HTT peer are still checked.
    // The complete MPDU's first descriptor is validated once on release.
    const bool encrypted = (connLE32(b.descriptor + 12) & (1u << 13)) != 0;
    UInt32 offset = 0;
    do {
        UInt8 frame[kEthernetFrameMax];
        UInt32 next = 0;
        const UInt32 bytes = decodeEthernetRX(s, d, available, status, peer, frame, sizeof(frame), indicated, offset, &next);
        if (!bytes) {
            const UInt32 mode = (connLE32(d + 32) >> 8) & 3;
            if (!mappedPeer(s, peer) && !(d[300] & 1))
                return fail(ConnectionState::Peer);
            return fail((offset || (mode == 2 && available >= 314 && connBE16(d + 312) <= 1500)) ? ConnectionState::Aggregate : ConnectionState::Decap);
        }
        if (!(frame[0] & 1) && !sameMAC(frame, s.local))
            return fail(ConnectionState::Peer);
        if (frame[6] & 1)
            return fail(ConnectionState::Aggregate);
        if (s.secure && !encrypted && !(frame[12] == 0x88 && frame[13] == 0x8e))
            return fail(ConnectionState::Plaintext);
        if (s.secure && !s.portAuthorized && !(frame[12] == 0x88 && frame[13] == 0x8e))
            return fail(ConnectionState::Port);
        if (b.count == kRXSubframes || bytes > kRXBatchBytes - b.used)
            return fail(ConnectionState::Aggregate);
        b.offsets[b.count] = static_cast<UInt16>(b.used);
        b.lengths[b.count++] = static_cast<UInt16>(bytes);
        for (UInt32 i = 0; i < bytes; ++i)
            b.data[b.used + i] = frame[i];
        b.used += bytes;
        if (next && next <= offset)
            return fail(ConnectionState::Aggregate);
        offset = next;
    } while (offset);
    return true;
}

// 紧凑重排序条目：descriptor 与 native header 之后紧跟 offsets[count]、
// lengths[count] 与 data[used]，只复制实际 payload。不再把固定 16.6 KB 的
// RXBatch 整块 bcopy 到堆上，全局与单会话预算都按 allocBytes 计费。
// 该结构是可平凡构造的 POD：生产路径在 IOMalloc 得到的原始内存上直接
// 布局，由 rxReorderPack() 逐字段写入，不需要 placement new。
struct RXReorderEntry {
    UInt8 descriptor[300];
    UInt8 nativeHeader[24];
    UInt16 peer, sequence;
    UInt32 used, count, allocBytes, rxKeyEpoch;
    UInt64 queuedAt;
    UInt8 tid;
    bool nativeHeaderValid;
    UInt16 *offsets() { return reinterpret_cast<UInt16 *>(this + 1); }
    const UInt16 *offsets() const { return reinterpret_cast<const UInt16 *>(this + 1); }
    UInt16 *lengths() { return offsets() + count; }
    const UInt16 *lengths() const { return offsets() + count; }
    UInt8 *payload() { return reinterpret_cast<UInt8 *>(lengths() + count); }
    const UInt8 *payload() const { return reinterpret_cast<const UInt8 *>(lengths() + count); }
};
inline UInt32 rxReorderEntryBytes(UInt32 count, UInt32 used)
{
    return static_cast<UInt32>(sizeof(RXReorderEntry)) + 4u * count + used;
}
// 把已通过校验的批次压缩进 e。返回 false 表示几何不合法，调用者必须按
// 分配失败处理（丢帧并计数），不得登记槽位。
inline bool rxReorderPack(RXReorderEntry &e, const RXBatch &b)
{
    if (!b.count || b.count > kRXSubframes || b.used > kRXBatchBytes)
        return false;
    const UInt32 lastEnd = static_cast<UInt32>(b.offsets[b.count - 1]) + b.lengths[b.count - 1];
    if (lastEnd > b.used)
        return false;
    e.allocBytes = rxReorderEntryBytes(b.count, b.used);
    e.count = b.count;
    e.used = b.used;
    e.peer = b.peer;
    e.sequence = b.sequence;
    e.rxKeyEpoch = b.rxKeyEpoch;
    e.queuedAt = 0;
    e.tid = b.tid;
    e.nativeHeaderValid = b.nativeHeaderValid;
    UInt16 *offsets = e.offsets(), *lengths = e.lengths();
    UInt8 *payload = e.payload();
    for (UInt32 i = 0; i < b.count; ++i) {
        offsets[i] = b.offsets[i];
        lengths[i] = b.lengths[i];
    }
    for (UInt32 i = 0; i < 300; ++i)
        e.descriptor[i] = b.descriptor[i];
    for (UInt32 i = 0; i < 24; ++i)
        e.nativeHeader[i] = b.nativeHeader[i];
    for (UInt32 i = 0; i < b.used; ++i)
        payload[i] = b.data[i];
    return true;
}

// Bounded host reorder used for RX_IND only. Explicit IN_ORD_PADDR ownership
// already implies firmware ordering and is never re-reordered here.
struct RXReorder {
    struct Session {
        RXReorderEntry *slots[64] {};
        UInt16 peer = 0, head = 0;
        UInt8 tid = 0;
        UInt32 generation = 0, pending = 0, bytes = 0;
        bool initialized = false;
        UInt64 gapSince = 0;
    } sessions[64] {};
    UInt32 held = 0, queued = 0, released = 0, duplicates = 0, late = 0, timeouts = 0, holes = 0, overflow = 0;
    // 诊断：heldBytes/peakHeldBytes 是紧凑存储的真实占用，copiedBytes 是
    // 实际复制的 payload 字节数，sessionOverflow 是因单会话配额被拒的帧数，
    // maxHoldMs 是最长保留时长。
    UInt32 heldBytes = 0, peakHeldBytes = 0, copiedBytes = 0, sessionOverflow = 0;
    UInt64 maxHoldMs = 0;
    static UInt16 distance(UInt16 a, UInt16 b) { return static_cast<UInt16>((a - b) & 4095); }
    static RXFrames framesOf(const RXReorderEntry &e)
    {
        RXFrames f;
        f.descriptor = e.descriptor;
        f.data = e.payload();
        f.offsets = e.offsets();
        f.lengths = e.lengths();
        f.nativeHeader = e.nativeHeader;
        f.count = e.count;
        f.rxKeyEpoch = e.rxKeyEpoch;
        f.peer = e.peer;
        f.sequence = e.sequence;
        f.nativeHeaderValid = e.nativeHeaderValid;
        return f;
    }
    // destroy 负责按变长长度（allocBytes）释放；reorder 在释放前统一擦除整个
    // 条目，因此 destroy 只拿到已清零的内存与该块的字节数。
    template <class Release, class Destroy>
    void step(Session &q, bool discard, UInt64 now, Release release, Destroy destroy)
    {
        RXReorderEntry *&p = q.slots[q.head & 63];
        if (p) {
            RXReorderEntry *e = p;
            p = nullptr;
            const UInt32 bytes = e->allocBytes;
            --held;
            --q.pending;
            q.bytes -= bytes;
            heldBytes -= bytes;
            if (!discard) {
                if (now > e->queuedAt && now - e->queuedAt > maxHoldMs)
                    maxHoldMs = now - e->queuedAt;
                release(framesOf(*e));
                ++released;
            }
            AthSecurity::wipe(e, bytes);
            destroy(e, bytes);
        } else if (q.pending)
            ++holes;
        q.head = static_cast<UInt16>((q.head + 1) & 4095);
    }
    template <class Release, class Destroy>
    void ready(Session &q, UInt64 now, Release release, Destroy destroy)
    {
        while (q.slots[q.head & 63])
            step(q, false, now, release, destroy);
        q.gapSince = now;
    }
    template <class Clone, class Release, class Destroy>
    void receive(ConnectionState &s, RXBatch &b, UInt64 now, Clone clone, Release release, Destroy destroy)
    {
        if (b.failed || !b.count)
            return;
        UInt32 index = 64;
        if (!s.firmwareReorder && b.tid < 16 && !b.fragment && !(b.descriptor[240] & 1))
            for (UInt32 i = 0; i < 64; ++i)
                if (s.ba[i].window && s.ba[i].peer == b.peer && s.ba[i].tid == b.tid) {
                    index = i;
                    break;
                }
        if (index == 64) {
            // One batch is one complete MPDU, including every A-MSDU MSDU.
            // CCMP uses the PN gate at delivery; never let unauthenticated
            // encrypted input poison the sequence cache before that gate.
            if (!s.secure) {
                const UInt8 *h = b.descriptor + 236;
                const UInt16 fc = htcReadLE16(h);
                const UInt8 tid = b.tid < 17 ? b.tid : 16;
                const bool group = (h[4] & 1) != 0;
                UInt16 &last = group ? s.groupSeq[tid] : s.pairSeq[tid];
                bool &valid = group ? s.groupSeqValid[tid] : s.pairSeqValid[tid];
                if ((fc & 0x0800) && valid && last == b.sequence) {
                    ++duplicates;
                    rxDrop(s, ConnectionState::Duplicate);
                    return;
                }
                last = b.sequence;
                valid = true;
            }
            release(rxBatchFrames(b));
            return;
        }
        auto &q = sessions[index];
        if (!q.initialized || q.peer != b.peer || q.tid != b.tid || q.generation != s.ba[index].generation) {
            clear(q, true, release, destroy);
            q.initialized = true;
            q.peer = b.peer;
            q.tid = b.tid;
            q.head = s.ba[index].startValid ? s.ba[index].startSeq : b.sequence;
            q.generation = s.ba[index].generation;
            q.gapSince = now;
        }
        UInt16 delta = distance(b.sequence, q.head);
        if (delta >= 2048) {
            ++late;
            rxDrop(s, ConnectionState::Duplicate);
            return;
        }
        const UInt32 window = s.ba[index].window;
        while (delta >= window) {
            step(q, false, now, release, destroy);
            --delta;
        }
        if (!delta) {
            release(rxBatchFrames(b));
            q.head = static_cast<UInt16>((q.head + 1) & 4095);
            ready(q, now, release, destroy);
            return;
        }
        if (q.slots[b.sequence & 63]) {
            ++duplicates;
            rxDrop(s, ConnectionState::Duplicate);
            return;
        }
        // 按实际 payload 计费：全局预算限制总内存，单会话配额保证多 Peer/TID
        // 之间的公平性，任何一项超限都只丢当前帧。
        const UInt32 cost = rxReorderEntryBytes(b.count, b.used);
        if (cost > kReorderBudgetBytes || heldBytes + cost > kReorderBudgetBytes) {
            ++overflow;
            rxDrop(s, ConnectionState::Allocation);
            return;
        }
        if (cost > kReorderSessionBudgetBytes || q.bytes + cost > kReorderSessionBudgetBytes) {
            ++sessionOverflow;
            rxDrop(s, ConnectionState::Allocation);
            return;
        }
        RXReorderEntry *copy = clone(b);
        if (!copy) {
            rxDrop(s, ConnectionState::Allocation);
            return;
        }
        copy->queuedAt = now;
        if (!q.pending)
            q.gapSince = now;
        q.slots[b.sequence & 63] = copy;
        ++held;
        ++q.pending;
        q.bytes += copy->allocBytes;
        heldBytes += copy->allocBytes;
        copiedBytes += b.used;
        if (heldBytes > peakHeldBytes)
            peakHeldBytes = heldBytes;
        ++queued;
    }
    template <class Release, class Destroy>
    void clear(Session &q, bool discard, Release release, Destroy destroy)
    {
        for (UInt32 n = 0; n < 64; ++n)
            if (q.slots[n]) {
                RXReorderEntry *e = q.slots[n];
                q.slots[n] = nullptr;
                const UInt32 bytes = e->allocBytes;
                --held;
                --q.pending;
                q.bytes -= bytes;
                heldBytes -= bytes;
                if (!discard)
                    release(framesOf(*e));
                AthSecurity::wipe(e, bytes);
                destroy(e, bytes);
            }
        q.bytes = 0;
        q.initialized = false;
    }
    template <class Release, class Destroy>
    void poll(ConnectionState &s, UInt64 now, Release release, Destroy destroy)
    {
        for (UInt32 i = 0; i < 64; ++i) {
            auto &q = sessions[i];
            if (!q.initialized)
                continue;
            if (s.ba[i].discardPending ||
                (s.ba[i].window && (s.ba[i].generation != q.generation || s.ba[i].peer != q.peer || s.ba[i].tid != q.tid))) {
                // Peer unmap/remap invalidates identity, unlike DELBA. A fresh
                // ADDBA also invalidates the old generation before any release.
                clear(q, true, release, destroy);
                continue;
            }
            if (s.firmwareReorder || !s.ba[i].window || s.ba[i].peer != q.peer || s.ba[i].tid != q.tid) {
                // DELBA: drain in sequence order, then forget the session.
                for (UInt32 n = 0; n < 64; ++n)
                    step(q, false, now, release, destroy);
                q.initialized = false;
                continue;
            }
            if (now - q.gapSince < 100)
                continue;
            UInt32 skip = 64;
            for (UInt32 n = 0; n < 64; ++n)
                if (q.slots[(q.head + n) & 63]) {
                    skip = n;
                    break;
                }
            if (skip == 64)
                continue;
            ++timeouts;
            for (UInt32 n = 0; n < skip; ++n)
                step(q, false, now, release, destroy);
            ready(q, now, release, destroy);
        }
    }
    template <class Destroy>
    void discardForKeyChange(Destroy destroy)
    {
        // Buffered plaintext belongs to the old key epoch. Keep the BA session
        // and advance past its queued sequence numbers instead of restarting
        // from the original ADDBA SSN after a rekey.
        for (auto &q : sessions) {
            for (UInt32 n = 0; n < 64 && q.pending; ++n)
                step(q, true, 0, [](const RXFrames &) { }, destroy);
            q.gapSince = 0;
        }
    }
    template <class Destroy>
    void reset(Destroy destroy)
    {
        for (auto &q : sessions)
            clear(q, true, [](const RXFrames &) { }, destroy);
    }
};
} // namespace Ath10k
