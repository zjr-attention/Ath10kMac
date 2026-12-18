#include <cassert>
#include <initializer_list>
#include <cstring>
#include "../app/Ath10kAppWire.hpp"
int main()
{
    AthControl::Response r {};
    AthApp::BSSView b;
    r.data[0] = 32;
    r.data[1] = 1;
    r.data[41] = 1;
    r.data[42] = 4;
    // Prefix-only legacy, SNR-only extension, and full extension.
    assert(b.parse(r.data, 48) && b.rsnLength == 4 && !b.flags && !b.snr);
    r.data[48] = 2;
    assert(b.parse(r.data, 52) && b.snr == 2 && !b.flags);
    r.data[52] = 2;
    assert(b.parse(r.data, 56) && b.flags == 2 && b.snr == 2);
    for (size_t n = 0; n < 48; ++n)
        assert(!b.parse(r.data, n));
    for (size_t n : { 49u, 50u, 51u, 53u, 54u, 55u, 57u, 513u })
        assert(!b.parse(r.data, n));
    assert(!b.parse(nullptr, 56));
    r.data[0] = 33;
    assert(!b.parse(r.data, 56));
    r.data[0] = 32;
    r.data[42] = 255;
    r.data[43] = 255;
    assert(!b.parse(r.data, 56));
    r.data[42] = 2;
    r.data[43] = 1;
    assert(!b.parse(r.data, 310)); // 258 bytes, even if in buffer
    r.data[42] = 1;
    assert(b.parse(r.data, 309) && b.rsnLength == 257);
    r.data[1] = 2;
    assert(!b.parse(r.data, 309));
    r.data[1] = 1;
    r.data[41] = 2;
    assert(!b.parse(r.data, 309));
    // Raw binary and maximum-size SSID are not rejected by UTF-8 decoding.
    r.data[41] = 0;
    r.data[1] = 0;
    r.data[42] = r.data[43] = 0;
    r.data[8] = 0xff;
    assert(b.parse(r.data, 44));
    // Saved authentication types must match exactly, including group cipher.
    assert(AthApp::networkSecurity(r.data, 44) == AthApp::Open);
    for (auto saved : { AthApp::Unknown, AthApp::Open, AthApp::WPA2CCMP, AthApp::WPA2TKIPGroup, AthApp::Unsupported })
        for (auto observed : { AthApp::Unknown, AthApp::Open, AthApp::WPA2CCMP, AthApp::WPA2TKIPGroup, AthApp::Unsupported })
            assert(AthApp::matchesSavedSecurity(saved, observed) == (saved == observed && AthApp::usableSecurity(saved)));
    r.data[1] = r.data[41] = 1;
    r.data[42] = sizeof(AthSecurity::stationRSN);
    memcpy(r.data + 44, AthSecurity::stationRSN, sizeof(AthSecurity::stationRSN));
    assert(AthApp::networkSecurity(r.data, 44 + r.data[42]) == AthApp::WPA2CCMP);
    r.data[42] = sizeof(AthSecurity::stationRSNTKIP);
    memcpy(r.data + 44, AthSecurity::stationRSNTKIP, sizeof(AthSecurity::stationRSNTKIP));
    assert(AthApp::networkSecurity(r.data, 44 + r.data[42]) == AthApp::WPA2TKIPGroup);
    r.data[41] = 0;
    assert(AthApp::networkSecurity(r.data, 44 + r.data[42]) == AthApp::Unsupported);
    assert(AthApp::networkSecurity(r.data, 43) == AthApp::Unknown);
    AthControl::Response info {};
    info.data[1] = 1;
    assert(!AthApp::stationDFS(info));
    info.length = 3;
    assert(!AthApp::stationDFS(info));
    info.length = 4;
    assert(AthApp::stationDFS(info));
    info.version = 2;
    assert(!AthApp::stationDFS(info));
    info.version = 1;
    info.length = 513;
    assert(!AthApp::stationDFS(info));
    info.length = 112;
    assert(AthApp::stationDFS(info));
    info.data[1] = 0;
    assert(!AthApp::stationDFS(info));
    // Recoverable scan failure uses the existing Info flags, not a new ABI.
    info.data[108] = 3;
    assert(AthApp::scanFailed(info));
    info.length = 111;
    assert(!AthApp::scanFailed(info));
    info.length = 513;
    assert(!AthApp::scanFailed(info));
    info.length = 112;
    info.version = 2;
    assert(!AthApp::scanFailed(info));
    info.version = AthControl::version;
    for (uint8_t flags : { 0, 1, 2, 4, 5, 8, 9 }) {
        info.data[108] = flags;
        assert(!AthApp::scanFailed(info));
    }
    info.data[108] = 11;
    assert(AthApp::scanFailed(info));
    for (uint8_t flags : { 0, 1, 2, 3, 4, 8, 9, 11 }) {
        info.data[108] = flags;
        assert(!AthApp::scanCancelled(info));
    }
    for (uint8_t flags : { 5, 7, 13, 15 }) {
        info.data[108] = flags;
        assert(AthApp::scanCancelled(info));
    }
    info.length = 111;
    assert(!AthApp::scanCancelled(info));
    info.length = 513;
    assert(!AthApp::scanCancelled(info));
    info.length = 112;
    info.version = 2;
    assert(!AthApp::scanCancelled(info));
    info.version = AthControl::version;
    // Live delivered RX counter extension at Info[112..119], little-endian u64.
    uint64_t rx = 0;
    info.length = 119;
    assert(!AthApp::deliveredRxBytes(info, rx));
    info.length = 120;
    info.data[112] = 0xf0;
    info.data[113] = 0xde;
    info.data[114] = 0xbc;
    info.data[115] = 0x9a;
    info.data[116] = 0x78;
    info.data[117] = 0x56;
    info.data[118] = 0x34;
    info.data[119] = 0x12;
    assert(AthApp::deliveredRxBytes(info, rx) && rx == UINT64_C(0x123456789abcdef0));
    info.version = 2;
    assert(!AthApp::deliveredRxBytes(info, rx));
    info.version = AthControl::version;
    info.length = 513;
    assert(!AthApp::deliveredRxBytes(info, rx));
    info.length = 120;

    for (uint8_t c : { 1, 36, 149, 165 })
        assert(AthApp::channelSupported(c, false) && AthApp::channelSupported(c, true));
    for (uint8_t c : { 52, 100, 144 })
        assert(!AthApp::channelSupported(c, false) && AthApp::channelSupported(c, true));
}
