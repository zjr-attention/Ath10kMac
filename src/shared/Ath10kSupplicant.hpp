#pragma once
#include "Ath10kSecurity.hpp"
namespace AthSecurity {
// Crypto supplies HMAC-SHA1 and AES-128-ECB decrypt (CommonCrypto on macOS).
// Limited RSN/PSK, CCMP pairwise, CCMP or TKIP group, descriptor version 2.
// No EAP, TKIP pairwise or PMF. Group and pairwise rekey retain replay protection.
// Retransmitted M3 returns cached M4; never asks the driver to reinstall a key.
template <class Crypto>
class Supplicant {
    uint8_t pmk[32] {}, ptk[48] {}, snonce[32] {}, anonce[32] {}, local[6] {}, ap[6] {};
    uint8_t apRSN[257] {}, savedM3[512] {}, m2[160] {}, m4[128] {};
    size_t rsnLength = 0, savedLength = 0, m2Length = 0, m4Length = 0;
    uint64_t replay1 = 0, replay3 = 0;
    unsigned state = 0;
    uint8_t establishedPTK[48] {}, establishedANonce[32] {}, establishedSNonce[32] {}, currentGTK[32] {};
    uint8_t savedGroup[512] {}, groupAck[128] {};
    size_t savedGroupLength = 0, groupAckLength = 0;
    uint64_t groupReplay = 0, pairwiseSinceMs = 0;
    uint8_t currentGTKIndex = 0, groupCipher = 0;
    bool pairRekey = false, pairwiseTimerArmed = false;
    // 候选重密钥的时间基准：nowMs 由 receiveAt 提供（直接调用 receive 时为 0）；
    // candidateMs 记录上一次创建候选的时刻，用于限制未认证 M1 的触发频率。
    uint64_t nowMs = 0, candidateMs = 0;
    static constexpr uint64_t kPairRekeyCooldownMs = 5000;
    bool derive()
    {
        static constexpr char label[] = "Pairwise key expansion";
        uint8_t input[sizeof(label) + 76 + 1] {}, digest[20] {};
        copy(input, (const uint8_t *)label, sizeof(label));
        size_t at = sizeof(label);
        auto less = [](const uint8_t *a, const uint8_t *b, size_t n) {for(size_t i=0;i<n;++i){if(a[i]!=b[i])return a[i]<b[i];}return false; };
        bool swap = less(local, ap, 6);
        copy(input + at, swap ? local : ap, 6);
        copy(input + at + 6, swap ? ap : local, 6);
        at += 12;
        swap = less(snonce, anonce, 32);
        copy(input + at, swap ? snonce : anonce, 32);
        copy(input + at + 32, swap ? anonce : snonce, 32);
        for (unsigned block = 0; block < 3; ++block) {
            input[sizeof(input) - 1] = uint8_t(block);
            if (!Crypto::hmac(pmk, 32, input, sizeof(input), digest)) {
                wipe(input, sizeof(input));
                wipe(digest, sizeof(digest));
                return false;
            }
            copy(ptk + 20 * block, digest, block == 2 ? 8 : 20);
        }
        wipe(input, sizeof(input));
        wipe(digest, sizeof(digest));
        return true;
    }
    bool mic(uint8_t *p, size_t n, const uint8_t *kck)
    {
        uint8_t digest[20] {};
        bool ok = Crypto::hmac(kck, 16, p, n, digest);
        if (ok)
            copy(p + 81, digest, 16);
        wipe(digest, 20);
        return ok;
    }
    size_t response(uint8_t *frame, const uint8_t *request, bool second, bool group = false, const uint8_t *kck = nullptr)
    {
        size_t rsnBytes = 0;
        const uint8_t *rsn = stationRSNForGroup(groupCipher, rsnBytes);
        if (second && !rsn)
            return 0;
        size_t n = 99 + (second ? rsnBytes : 0);
        wipe(frame, n + 14);
        copy(frame, ap, 6);
        copy(frame + 6, local, 6);
        frame[12] = 0x88;
        frame[13] = 0x8e;
        uint8_t *p = frame + 14;
        p[0] = request[0];
        p[1] = 3;
        put16(p + 2, uint16_t(n - 4));
        p[4] = 2;
        put16(p + 5, second ? 0x010a : (group ? 0x0302 : 0x030a));
        copy(p + 9, request + 9, 8);
        if (second) {
            copy(p + 17, snonce, 32);
            put16(p + 97, uint16_t(rsnBytes));
            copy(p + 99, rsn, rsnBytes);
        }
        return mic(p, n, kck ? kck : ptk) ? n + 14 : 0;
    }
    bool unwrap(const uint8_t *in, size_t n, uint8_t *out, const uint8_t *kek)
    {
        if (n < 24 || n > 392 || n % 8)
            return false;
        uint8_t a[8], b[16], dec[16];
        copy(a, in, 8);
        copy(out, in + 8, n - 8);
        size_t blocks = n / 8 - 1;
        bool ok = true;
        for (int j = 5; j >= 0 && ok; --j)
            for (size_t i = blocks; i > 0; --i) {
                copy(b, a, 8);
                uint64_t t = blocks * unsigned(j) + i;
                for (unsigned k = 0; k < 8; ++k)
                    b[7 - k] ^= uint8_t(t >> (8 * k));
                copy(b + 8, out + 8 * (i - 1), 8);
                if (!Crypto::decrypt(kek, b, dec)) {
                    ok = false;
                    break;
                }
                copy(a, dec, 8);
                copy(out + 8 * (i - 1), dec + 8, 8);
            }
        for (uint8_t c : a)
            if (c != 0xa6)
                ok = false;
        wipe(a, 8);
        wipe(b, 16);
        wipe(dec, 16);
        if (!ok)
            wipe(out, n - 8);
        return ok;
    }

public:
    enum Result { Ignore,
                  Reply,
                  Keys,
                  Fatal,
                  GroupKeys,
                  PairKeys };
    static constexpr size_t keyPayloadLength = 56;
    // PTK[16], GTK[32], group cipher[1], GTK index[1], GTK RSC[6].
    uint8_t output[160] {}, keys[keyPayloadLength] {};
    size_t outputLength = 0;
    const char *error = "none";
    bool pairwisePending() const { return pairRekey; }
    void cancelPairwiseAttempt()
    {
        if (!pairwisePending())
            return;
        copy(ptk, establishedPTK, 48);
        copy(anonce, establishedANonce, 32);
        copy(snonce, establishedSNonce, 32);
        pairRekey = false;
        state = 3;
        outputLength = 0;
        pairwiseTimerArmed = false;
        pairwiseSinceMs = 0;
        replay1 = replay3;
        wipe(m2, sizeof(m2));
        m2Length = 0;
        wipe(output, sizeof(output));
    }
    // 未认证的 M1 不能无限制地驱动 STA 生成 M2（那等于提供离线爆破素材）。
    // 没有时间信息时（nowMs 为 0，直接调用 receive）保持原行为。
    bool candidateAllowed() const
    {
        if (!nowMs || !candidateMs)
            return true;
        return nowMs < candidateMs || nowMs - candidateMs >= kPairRekeyCooldownMs;
    }
    // A candidate M1 is not authenticated. Never let retries extend its lifetime.
    bool expirePairwiseAttempt(uint64_t nowMs)
    {
        if (!pairwisePending() || !pairwiseTimerArmed || nowMs < pairwiseSinceMs || nowMs - pairwiseSinceMs < 10000)
            return false;
        cancelPairwiseAttempt();
        return true;
    }
    Result receiveAt(const uint8_t *frame, size_t length, uint64_t nowMs)
    {
        const bool pending = pairwisePending();
        this->nowMs = nowMs;
        const Result result = receive(frame, length);
        this->nowMs = 0;
        if (!pending && pairwisePending()) {
            pairwiseSinceMs = nowMs;
            pairwiseTimerArmed = true;
        }
        if (!pairwisePending()) {
            pairwiseTimerArmed = false;
            pairwiseSinceMs = 0;
        }
        return result;
    }
    ~Supplicant() { reset(); }
    void reset()
    {
        wipe(this, sizeof(*this));
        error = "none";
    }
    bool begin(const uint8_t *master, const uint8_t *nonce, const uint8_t *station, const uint8_t *bssid, const uint8_t *rsn, size_t n)
    {
        reset();
        if (!supportsWPA2(rsn, n))
            return false;
        groupCipher = wpa2GroupCipher(rsn, n);
        copy(pmk, master, 32);
        copy(snonce, nonce, 32);
        copy(local, station, 6);
        copy(ap, bssid, 6);
        copy(apRSN, rsn, n);
        rsnLength = n;
        state = 1;
        return true;
    }
    Result fail(const char *reason)
    {
        error = reason;
        return Fatal;
    }
    Result receive(const uint8_t *frame, size_t length)
    {
        outputLength = 0;
        if (!state || length < 113 || length > 512 || !equal(frame, local, 6) || !equal(frame + 6, ap, 6) || frame[12] != 0x88 || frame[13] != 0x8e)
            return Ignore;
        const uint8_t *p = frame + 14;
        size_t n = size_t(be16(p + 2)) + 4;
        if ((p[0] != 1 && p[0] != 2) || p[1] != 3 || p[4] != 2 || n < 99 || n > length - 14 || size_t(be16(p + 97)) + 99 != n)
            return Ignore;
        uint16_t info = be16(p + 5);
        uint64_t replay = be64(p + 9);
        if (info == 0x008a) {
            if (be16(p + 7) != 16)
                return Ignore;
            uint8_t nz = 0;
            for (unsigned i = 0; i < 32; ++i)
                nz |= p[17 + i];
            if (!nz)
                return Ignore;
            if (state >= 3) {
                // M1 未认证。候选材料（nonce/PTK）与已建立状态分离：候选期间
                // state 保持 3，组密钥重密钥与真实 M3 都不会被冻结，只有验证
                // 通过的 M3 才会把候选提升为已建立密钥。
                if (!pairRekey) {
                    if (replay <= replay3 || replay <= groupReplay || equal(p + 17, anonce, 32) || !candidateAllowed())
                        return Ignore;
                    if (!Crypto::random(snonce, 32))
                        return fail("Failed to generate rekey nonce.");
                    copy(anonce, p + 17, 32);
                    if (!derive())
                        return fail("Failed to derive the new PTK.");
                    pairRekey = true;
                    candidateMs = nowMs;
                    replay1 = replay;
                } else if (replay < replay1 || !equal(p + 17, anonce, 32)) {
                    // 已有候选：只接受同一轮的重传（重发同一份 M2），绝不因为
                    // 新的 M1 重新生成 SNonce 或重新派生 PTK。
                    return Ignore;
                }
            }
            if (state == 2 && (replay < replay1 || !equal(p + 17, anonce, 32)))
                return Ignore;
            if (state == 1) {
                copy(anonce, p + 17, 32);
                if (!derive())
                    return fail("Failed to derive the PTK.");
            }
            replay1 = replay;
            m2Length = response(m2, p, true);
            if (!m2Length)
                return fail("Message 2 MIC failed.");
            copy(output, m2, m2Length);
            outputLength = m2Length;
            // 候选重密钥期间保持"已建立"状态；只有初次握手才进入 state 2。
            if (!pairRekey)
                state = 2;
            return Reply;
        }
        if (state >= 3 && info == 0x1382) {
            if (replay < groupReplay || replay <= replay3)
                return Ignore;
            if (replay == groupReplay) {
                if (n != savedGroupLength || !equal(p, savedGroup, n))
                    return Ignore;
                copy(output, groupAck, groupAckLength);
                outputLength = groupAckLength;
                return Reply;
            }
            uint8_t check[512] {}, plain[384] {}, candidate[keyPayloadLength] {};
            copy(check, p, n);
            wipe(check + 81, 16);
            bool verified = mic(check, n, establishedPTK) && equal(check + 81, p + 81, 16);
            wipe(check, sizeof(check));
            if (!verified)
                return Ignore;
            size_t encrypted = be16(p + 97);
            if (!unwrap(p + 99, encrypted, plain, establishedPTK + 16)) {
                wipe(plain, sizeof(plain));
                return fail("Invalid rekey GTK.");
            }
            size_t bytes = encrypted - 8, at = 0;
            bool haveGTK = false, valid = true;
            copy(candidate + 50, p + 65, 6);
            candidate[48] = groupCipher;
            while (at < bytes) {
                if (plain[at] == 221 && (at + 1 == bytes || plain[at + 1] == 0)) {
                    for (size_t j = at + 1; j < bytes; ++j)
                        if (plain[j])
                            valid = false;
                    break;
                }
                if (bytes - at < 2 || size_t(plain[at + 1]) + 2 > bytes - at) {
                    valid = false;
                    break;
                }
                size_t len = size_t(plain[at + 1]) + 2;
                if (plain[at] == 48 && (len != rsnLength || !equal(plain + at, apRSN, len)))
                    valid = false;
                if (plain[at] == 221 && len >= 6 && suite(plain + at + 2, 1)) {
                    const size_t gtkBytes = groupCipher == cipherTKIP ? 32 : 16;
                    if (haveGTK || len != 8 + gtkBytes || (plain[at + 6] & 0xf8) || plain[at + 7])
                        valid = false;
                    else {
                        candidate[49] = plain[at + 6] & 3;
                        copy(candidate + 16, plain + at + 8, gtkBytes);
                    }
                    haveGTK = true;
                }
                at += len;
            }
            if (!valid || !haveGTK) {
                wipe(candidate, sizeof(candidate));
                wipe(plain, sizeof(plain));
                return fail("Invalid GTK KDE.");
            }
            const size_t gtkBytes = groupCipher == cipherTKIP ? 32 : 16;
            const bool sameKey = equal(currentGTK, candidate + 16, gtkBytes);
            if (sameKey && currentGTKIndex != candidate[49]) {
                wipe(candidate, sizeof(candidate));
                wipe(plain, sizeof(plain));
                return fail("GTK reused at another index.");
            }
            groupAckLength = response(groupAck, p, false, true, establishedPTK);
            if (!groupAckLength) {
                wipe(candidate, sizeof(candidate));
                wipe(plain, sizeof(plain));
                return fail("GTK rekey MIC failed.");
            }
            copy(savedGroup, p, n);
            savedGroupLength = n;
            groupReplay = replay;
            copy(output, groupAck, groupAckLength);
            outputLength = groupAckLength;
            if (!sameKey) {
                copy(keys, candidate, keyPayloadLength);
                copy(currentGTK, candidate + 16, gtkBytes);
                currentGTKIndex = candidate[49];
            }
            wipe(candidate, sizeof(candidate));
            wipe(plain, sizeof(plain));
            return sameKey ? Reply : GroupKeys;
        }
        if (info != 0x13ca) {
            // Unsupported descriptors cannot trigger key replacement.
            return Ignore;
        }
        if (state < 2 || be16(p + 7) != 16 || !equal(p + 17, anonce, 32))
            return Ignore;
        // 有候选时 state 仍是 3，但这一帧是候选 M3，必须走下面的 MIC 校验与
        // 密钥提升逻辑，不能落进"已建立 M3 重传"的快捷分支。
        if (state >= 3 && !pairRekey) {
            if (replay == replay3 && n == savedLength && equal(p, savedM3, n)) {
                copy(output, m4, m4Length);
                outputLength = m4Length;
                return Reply;
            }
            // Authenticators may increment replay on a retry. Verify its MIC and
            // identical encrypted key data/RSC; acknowledge without reinstalling keys.
            if (replay > replay3 && n == savedLength && equal(p + 65, savedM3 + 65, 8) && equal(p + 97, savedM3 + 97, n - 97)) {
                uint8_t check[512] {};
                copy(check, p, n);
                wipe(check + 81, 16);
                bool verified = mic(check, n, establishedPTK) && equal(check + 81, p + 81, 16);
                wipe(check, sizeof(check));
                if (verified) {
                    m4Length = response(m4, p, false);
                    if (!m4Length)
                        return fail("Repeated response MIC failed.");
                    replay3 = replay;
                    copy(savedM3, p, n);
                    copy(output, m4, m4Length);
                    outputLength = m4Length;
                    return Reply;
                }
            }
            return Ignore;
        }
        if (replay <= replay1)
            return Ignore;
        uint8_t check[512] {}, plain[384] {};
        copy(check, p, n);
        wipe(check + 81, 16);
        if (!mic(check, n, ptk)) {
            wipe(check, sizeof(check));
            return fail("Cryptographic failure.");
        }
        bool verified = equal(check + 81, p + 81, 16);
        wipe(check, sizeof(check));
        if (!verified)
            return pairRekey ? Ignore : fail("Invalid MIC: check the network password.");
        size_t encrypted = be16(p + 97);
        if (!unwrap(p + 99, encrypted, plain, ptk + 16)) {
            wipe(plain, sizeof(plain));
            // 候选 M3 的密钥数据非法：丢弃候选、保留已建立密钥，不拆链路。
            if (pairRekey) {
                cancelPairwiseAttempt();
                return Ignore;
            }
            return fail("Invalid key data.");
        }
        size_t bytes = encrypted - 8, at = 0;
        bool haveRSN = false, haveGTK = false, valid = true;
        uint8_t candidate[keyPayloadLength] {};
        copy(candidate, ptk + 32, 16);
        copy(candidate + 50, p + 65, 6);
        candidate[48] = groupCipher;
        while (at < bytes) {
            if (plain[at] == 221 && (at + 1 == bytes || plain[at + 1] == 0)) {
                for (size_t j = at + 1; j < bytes; ++j)
                    if (plain[j])
                        valid = false;
                break;
            }
            if (bytes - at < 2 || size_t(plain[at + 1]) + 2 > bytes - at) {
                valid = false;
                break;
            }
            size_t len = plain[at + 1] + 2;
            if (plain[at] == 48) {
                if (haveRSN || len != rsnLength || !equal(plain + at, apRSN, len))
                    valid = false;
                haveRSN = true;
            }
            if (plain[at] == 221 && len >= 6 && suite(plain + at + 2, 1)) {
                const size_t gtkBytes = groupCipher == cipherTKIP ? 32 : 16;
                if (haveGTK || len != 8 + gtkBytes || (plain[at + 6] & 0xf8) || plain[at + 7])
                    valid = false;
                else {
                    candidate[49] = plain[at + 6] & 3;
                    copy(candidate + 16, plain + at + 8, gtkBytes);
                }
                haveGTK = true;
            }
            at += len;
        }
        if (!valid || !haveRSN || !haveGTK) {
            wipe(candidate, sizeof(candidate));
            wipe(plain, sizeof(plain));
            return fail("Invalid RSN or GTK in message 3.");
        }
        copy(keys, candidate, sizeof(keys));
        wipe(candidate, sizeof(candidate));
        wipe(plain, sizeof(plain));
        m4Length = response(m4, p, false);
        if (!m4Length)
            return fail("Message 4 MIC failed.");
        copy(savedM3, p, n);
        savedLength = n;
        replay3 = replay;
        state = 3;
        const bool wasRekey = pairRekey;
        copy(establishedPTK, ptk, 48);
        copy(establishedANonce, anonce, 32);
        copy(establishedSNonce, snonce, 32);
        copy(currentGTK, keys + 16, groupCipher == cipherTKIP ? 32 : 16);
        currentGTKIndex = keys[49];
        pairRekey = false;
        copy(output, m4, m4Length);
        outputLength = m4Length;
        return wasRekey ? PairKeys : Keys;
    }
    // PMK is retained only for the live session to permit pairwise rekey.
    // reset()/destruction wipe every key, nonce and cached handshake frame.
};
} // namespace AthSecurity
