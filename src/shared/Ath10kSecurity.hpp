#pragma once
#include <stdint.h>
#include <stddef.h>
namespace AthSecurity {
inline void wipe(void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--)
        *b++ = 0;
}
inline bool equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i)
        d |= a[i] ^ b[i];
    return d == 0;
}
inline uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (uint16_t(p[1]) << 8)); }
inline uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>((uint16_t(p[0]) << 8) | p[1]); }
inline void put16(uint8_t *p, uint16_t n)
{
    p[0] = static_cast<uint8_t>(n >> 8);
    p[1] = static_cast<uint8_t>(n);
}
inline uint64_t be64(const uint8_t *p)
{
    uint64_t n = 0;
    for (unsigned i = 0; i < 8; ++i)
        n = (n << 8) | p[i];
    return n;
}
inline void copy(uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        a[i] = b[i];
}
// RSN IEs selected by this STA: CCMP pairwise and either CCMP or TKIP group,
// always with PSK AKM and without PMF.
static constexpr uint8_t stationRSN[] = { 48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 2, 0, 0 };
static constexpr uint8_t stationRSNTKIP[] = { 48, 20, 1, 0, 0, 15, 172, 2, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 2, 0, 0 };
static constexpr uint8_t cipherTKIP = 2, cipherCCMP = 4;
inline bool suite(const uint8_t *p, uint8_t type) { return !p[0] && p[1] == 15 && p[2] == 172 && p[3] == type; }
inline uint8_t wpa2GroupCipher(const uint8_t *ie, size_t n)
{
    if (!ie || n < 8 || n > 257 || ie[0] != 48 || size_t(ie[1]) + 2 != n || le16(ie + 2) != 1)
        return 0;
    if (suite(ie + 4, cipherTKIP))
        return cipherTKIP;
    if (suite(ie + 4, cipherCCMP))
        return cipherCCMP;
    return 0;
}
inline const uint8_t *stationRSNForGroup(uint8_t group, size_t &n)
{
    if (group == cipherCCMP) {
        n = sizeof(stationRSN);
        return stationRSN;
    }
    if (group == cipherTKIP) {
        n = sizeof(stationRSNTKIP);
        return stationRSNTKIP;
    }
    n = 0;
    return nullptr;
}
// Parsed, bounded RSN summary. Parsing stays in the shared security layer;
// Station Engine consumes this value to make connection compatibility decisions.
struct RSNCapabilities {
    bool valid = false;
    bool ccmpPairwise = false;
    bool pskAKM = false;
    bool managementFrameProtectionRequired = false;
    bool peerKeyEnabled = false;
    bool extendedKeyID = false;
    uint8_t groupCipher = 0;
};
inline RSNCapabilities inspectWPA2(const uint8_t *ie, size_t n)
{
    RSNCapabilities result {};
    if (!ie || n < 20 || n > 257)
        return result;
    result.groupCipher = wpa2GroupCipher(ie, n);
    if (!result.groupCipher)
        return result;
    size_t p = 8;
    for (unsigned section = 0; section < 2; ++section) {
        if (n - p < 2)
            return result;
        unsigned count = le16(ie + p);
        p += 2;
        if (!count || count > (n - p) / 4)
            return result;
        for (unsigned i = 0; i < count; ++i, p += 4) {
            if (section == 0 && suite(ie + p, cipherCCMP))
                result.ccmpPairwise = true;
            if (section == 1 && suite(ie + p, 2))
                result.pskAKM = true;
        }
    }
    if (n > p) {
        if (n - p < 2)
            return RSNCapabilities {};
        const uint16_t caps = le16(ie + p);
        p += 2;
        result.managementFrameProtectionRequired = (caps & (1u << 6)) != 0;
        result.peerKeyEnabled = (caps & (1u << 9)) != 0;
        result.extendedKeyID = (caps & (1u << 13)) != 0;
    }
    if (n > p) {
        if (n - p < 2)
            return RSNCapabilities {};
        const unsigned count = le16(ie + p);
        p += 2;
        if (count > (n - p) / 16)
            return RSNCapabilities {};
        p += 16 * count;
    }
    if (n > p) {
        if (n - p != 4)
            return RSNCapabilities {};
        p += 4;
    }
    result.valid = p == n;
    return result;
}
// Compatibility wrapper retained for supplicant/control paths. The shared
// parser is authoritative; Station Engine owns the connection policy decision.
inline bool supportsWPA2(const uint8_t *ie, size_t n)
{
    const RSNCapabilities r = inspectWPA2(ie, n);
    return r.valid && r.ccmpPairwise && r.pskAKM &&
           !r.managementFrameProtectionRequired && !r.peerKeyEnabled && !r.extendedKeyID;
}

} // namespace AthSecurity
