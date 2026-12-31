// Hostile-input corpus for the firmware-facing parsers (P0-03 companion).
// Every frame here is attacker-controlled: truncation, oversized TLVs, integer
// wrap attempts and fixed-stack-array boundaries must end in a bounded reject,
// never an out-of-bounds access. Built with ASan/UBSan by scripts/run-tests.sh.
#include "Ath10kRxSetup.hpp"
#include "Ath10kRX.hpp"
#include <cassert>
#include <cstring>
#include <utility>
#include <vector>

namespace {
bool rejected(const char *error) { return error != nullptr; }
bool rejectedAs(const char *error, const char *expected)
{
    return error && !strcmp(error, expected);
}
UInt32 xorshift(UInt32 &state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

// ---- WMI bootstrap (SERVICE_READY / SERVICE_AVAILABLE) ---------------------

std::vector<UInt8> bootstrapFrame(UInt8 endpoint = 2, UInt32 tlvLen = 104)
{
    std::vector<UInt8> f(12 + 4 + tlvLen, 0);
    f[0] = endpoint;
    f[2] = static_cast<UInt8>((f.size() - 8) & 0xff);
    f[3] = static_cast<UInt8>(((f.size() - 8) >> 8) & 0xff);
    Ath10k::htcWriteLE32(f.data() + 8, 1); // WMI_SERVICE_READY_EVENTID
    Ath10k::htcWriteLE16(f.data() + 12, static_cast<UInt16>(tlvLen));
    Ath10k::htcWriteLE16(f.data() + 14, 32); // SERVICE_READY_EXT
    return f;
}
void fixPayload(std::vector<UInt8> &f)
{
    Ath10k::htcWriteLE16(f.data() + 2, static_cast<UInt16>(f.size() - 8));
}
// Appends a TLV after the 104-byte READY TLV, keeping "num_mem_reqs" in sync.
std::vector<UInt8> readyWithTLV(UInt32 tag, const std::vector<UInt8> &value, UInt32 reportedMemory)
{
    std::vector<UInt8> f = bootstrapFrame();
    Ath10k::htcWriteLE32(f.data() + 16 + 72, reportedMemory);
    const UInt32 at = static_cast<UInt32>(f.size());
    f.resize(at + 4 + value.size(), 0);
    Ath10k::htcWriteLE16(f.data() + at, static_cast<UInt16>(value.size()));
    Ath10k::htcWriteLE16(f.data() + at + 2, static_cast<UInt16>(tag));
    for (UInt32 i = 0; i < value.size(); ++i)
        f[at + 4 + i] = value[i];
    fixPayload(f);
    return f;
}
std::vector<UInt8> memoryRequest(UInt32 id, UInt32 unitBytes, UInt32 flags, UInt32 units)
{
    std::vector<UInt8> item(20, 0);
    Ath10k::htcWriteLE16(item.data(), 16);     // WMI_TLV_TAG_STRUCT_HOST_MEM_CHUNK
    Ath10k::htcWriteLE16(item.data() + 2, 34); // WMI_TLV_TAG_STRUCT_HOST_MEM_REQ
    Ath10k::htcWriteLE32(item.data() + 4, id);
    Ath10k::htcWriteLE32(item.data() + 8, unitBytes);
    Ath10k::htcWriteLE32(item.data() + 12, flags);
    Ath10k::htcWriteLE32(item.data() + 16, units);
    return item;
}
std::vector<UInt8> memoryArray(const std::vector<std::vector<UInt8>> &items)
{
    std::vector<UInt8> value;
    for (const auto &item : items)
        value.insert(value.end(), item.begin(), item.end());
    return value;
}
void expectBootstrap(const std::vector<UInt8> &frame, Ath10k::WMIBootstrapState &state, const char *expected)
{
    const char *error = Ath10k::parseWMIBootstrapEvent(frame.data(), static_cast<UInt32>(frame.size()), 2, state);
    if (!rejectedAs(error, expected)) {
        if (error)
            fprintf(stderr, "unexpected reject: %s (wanted %s)\n", error, expected);
        assert(false);
    }
}

void bootstrapTests()
{
    Ath10k::WMIBootstrapState state {};
    auto frame = bootstrapFrame();
    assert(!Ath10k::parseWMIBootstrapEvent(frame.data(), static_cast<UInt32>(frame.size()), 2, state));
    assert(state.serviceReady && state.fwBuild == 0 && state.memoryRequests == 0);

    // Every strict prefix of a valid frame must be rejected, not read past.
    for (UInt32 n = 0; n < frame.size(); ++n)
        assert(rejected(Ath10k::parseWMIBootstrapEvent(frame.data(), n, 2, state)));
    assert(rejected(Ath10k::parseWMIBootstrapEvent(nullptr, 120, 2, state)));

    // Oversized message and header-level mismatches.
    std::vector<UInt8> big(Ath10k::kWMIRxBytes + 1, 0);
    big[0] = 2;
    Ath10k::htcWriteLE16(big.data() + 2, static_cast<UInt16>(big.size() - 8));
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(big.data(), static_cast<UInt32>(big.size()), 2, state), "wmi-frame-size"));
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(frame.data(), static_cast<UInt32>(frame.size()), 3, state), "wmi-endpoint-mismatch"));

    // TLV length beyond the remaining bytes; TLV header split by the trailer.
    auto hostile = frame;
    Ath10k::htcWriteLE16(hostile.data() + 12, 0xffff);
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(hostile.data(), static_cast<UInt32>(hostile.size()), 2, state), "wmi-truncated-tlv"));
    hostile = frame;
    hostile[1] = Ath10k::kHTCTrailerPresent;
    hostile[4] = 105; // 3 bytes left before "end": a split TLV header
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(hostile.data(), static_cast<UInt32>(hostile.size()), 2, state), "wmi-truncated-tlv-header"));

    // Fixed READY TLV below its minimum size must not be reinterpreted.
    auto shortReady = bootstrapFrame(2, 103);
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(shortReady.data(), static_cast<UInt32>(shortReady.size()), 2, state), "wmi-service-ready-fixed-size"));
    // The reported memory-request count must match what was parsed.
    auto miscounted = bootstrapFrame();
    Ath10k::htcWriteLE32(miscounted.data() + 16 + 72, 1);
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(miscounted.data(), static_cast<UInt32>(miscounted.size()), 2, state), "wmi-memory-request-count"));

    // SERVICE_AVAILABLE bitmap: zero, oversized and truncated bitmap words.
    std::vector<UInt8> bitmap(4, 0);
    auto available = readyWithTLV(0x22f, bitmap, 0);
    Ath10k::htcWriteLE32(available.data() + 8, 3); // WMI_SERVICE_AVAILABLE_EVENTID
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(available.data(), static_cast<UInt32>(available.size()), 2, state), "wmi-service-available-bitmap-size"));
    Ath10k::htcWriteLE32(available.data() + 16, 129);
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(available.data(), static_cast<UInt32>(available.size()), 2, state), "wmi-service-available-bitmap-size"));
    Ath10k::htcWriteLE32(available.data() + 16, 128); // needs 16 words, none left
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(available.data(), static_cast<UInt32>(available.size()), 2, state), "wmi-service-available-bitmap-size"));
    bitmap.assign(8, 0);
    Ath10k::htcWriteLE32(bitmap.data(), 32);
    available = readyWithTLV(0x22f, bitmap, 0);
    Ath10k::htcWriteLE32(available.data() + 8, 3);
    assert(!Ath10k::parseWMIBootstrapEvent(available.data(), static_cast<UInt32>(available.size()), 2, state));
    assert(state.availableBits == 32 && state.availableCount == 1);

    // Host memory array: short items, invalid sizes, duplicate IDs, overflow.
    auto item = memoryRequest(1, 2048, 0, 4);
    auto truncatedItem = item;
    truncatedItem.resize(19);
    expectBootstrap(readyWithTLV(18, memoryArray({ truncatedItem }), 1), state, "wmi-memory-request-layout");
    auto badTag = item;
    Ath10k::htcWriteLE16(badTag.data(), 17);
    expectBootstrap(readyWithTLV(18, memoryArray({ badTag }), 1), state, "wmi-memory-request-layout");
    expectBootstrap(readyWithTLV(18, memoryArray({ memoryRequest(1, 0, 0, 4) }), 1), state, "wmi-memory-request-size");
    expectBootstrap(readyWithTLV(18, memoryArray({ memoryRequest(1, 0x200001u, 0, 1) }), 1), state, "wmi-memory-request-size");
    expectBootstrap(readyWithTLV(18, memoryArray({ memoryRequest(1, 2048, 8, 1) }), 1), state, "wmi-memory-request-size");
    expectBootstrap(readyWithTLV(18, memoryArray({ memoryRequest(1, 2048, 0, 0) }), 1), state, "wmi-memory-request-size");
    // units * aligned would wrap a 32-bit multiply without the explicit bound.
    expectBootstrap(readyWithTLV(18, memoryArray({ memoryRequest(1, 0x1ffffcu, 0, 0xffffffffu) }), 1), state, "wmi-memory-request-size");
    expectBootstrap(readyWithTLV(18, memoryArray({ item, item }), 2), state, "wmi-memory-request-duplicate");
    std::vector<std::vector<UInt8>> many;
    for (UInt32 i = 0; i < Ath10k::kWMIHostMemoryMax + 1; ++i)
        many.push_back(memoryRequest(i + 1, 2048, 0, 1));
    expectBootstrap(readyWithTLV(18, memoryArray(many), static_cast<UInt32>(many.size())), state, "wmi-memory-request-layout");
    std::vector<std::vector<UInt8>> tooBig;
    for (UInt32 i = 0; i < 5; ++i)
        tooBig.push_back(memoryRequest(i + 1, Ath10k::kWMIHostMemoryPerRequest, 0, 1));
    expectBootstrap(readyWithTLV(18, memoryArray(tooBig), static_cast<UInt32>(tooBig.size())), state, "wmi-memory-request-size");

    // Trailer records: short trailer, truncation, bad size and bad credits.
    auto trailer = bootstrapFrame();
    trailer[1] = Ath10k::kHTCTrailerPresent;
    trailer[4] = 2; // below the 4-byte record header minimum
    assert(rejectedAs(Ath10k::parseWMIBootstrapEvent(trailer.data(), static_cast<UInt32>(trailer.size()), 2, state), "wmi-trailer-length"));
    trailer = bootstrapFrame();
    trailer.resize(trailer.size() + 8);
    fixPayload(trailer);
    trailer[1] = Ath10k::kHTCTrailerPresent;
    trailer[4] = 8;
    const UInt32 tail = static_cast<UInt32>(trailer.size()) - 8;
    trailer[tail] = 1;
    trailer[tail + 1] = 6; // record length exceeds the trailer
    expectBootstrap(trailer, state, "wmi-truncated-trailer");
    trailer[tail + 1] = 2; // credit records are 4-byte multiples
    expectBootstrap(trailer, state, "wmi-credit-record-size");
    trailer[tail + 1] = 4; // credits were never initialized on this state
    expectBootstrap(trailer, state, "wmi-credit-report-invalid");
}

// ---- HTT setup notifications ----------------------------------------------

std::vector<UInt8> httFrame(UInt32 bodyBytes, UInt8 type)
{
    std::vector<UInt8> f(8 + bodyBytes, 0);
    f[0] = 3;
    Ath10k::htcWriteLE16(f.data() + 2, static_cast<UInt16>(bodyBytes));
    f[8] = type;
    return f;
}
void resetHTT(Ath10k::RxSetupState &state)
{
    state = {};
    state.ringOwned = true;
    state.addresses[0] = 0x1000;
    state.addresses[1] = 0x2000;
    state.addresses[2] = 0x3000;
    // 地址反向索引是解析器的前置条件：手工构造 addresses[] 后必须重建索引。
    Ath10k::rxAddressIndexRebuild(state);
}
const char *htt(const std::vector<UInt8> &f, Ath10k::RxSetupState &state)
{
    Ath10k::HTCCreditState credits {};
    return Ath10k::parseHTTSetup(f.data(), static_cast<UInt32>(f.size()), 3, credits, state);
}
std::vector<UInt8> httPaddr(const std::vector<std::pair<UInt32, UInt32>> &entries)
{
    std::vector<UInt8> f = httFrame(8 + static_cast<UInt32>(8 * entries.size()), 0x12);
    Ath10k::htcWriteLE16(f.data() + 14, static_cast<UInt16>(entries.size()));
    for (UInt32 i = 0; i < entries.size(); ++i) {
        Ath10k::htcWriteLE32(f.data() + 16 + 8 * i, entries[i].first);
        Ath10k::htcWriteLE16(f.data() + 20 + 8 * i, static_cast<UInt16>(entries[i].second));
    }
    return f;
}

void httTests()
{
    Ath10k::RxSetupState state {};
    resetHTT(state);
    assert(rejectedAs(htt({}, state), "htt-envelope"));
    assert(rejectedAs(htt({ 2, 0, 0, 0, 0, 0, 0, 0, 0 }, state), "htt-envelope"));
    auto frame = httFrame(4, 0);
    frame[1] = 0x10;
    assert(rejectedAs(htt(frame, state), "htt-flags"));
    frame = httFrame(4, 0);
    Ath10k::htcWriteLE16(frame.data() + 2, 0xffff);
    assert(rejectedAs(htt(frame, state), "htt-length"));
    // VERSION_CONF is only valid after an explicit request.
    assert(rejectedAs(htt(httFrame(4, 0), state), "htt-version-unexpected"));
    state.versionRequested = true;
    auto version = httFrame(4, 0);
    version[10] = 4;
    assert(rejectedAs(htt(version, state), "htt-version-unsupported"));
    version[10] = 2;
    assert(!htt(version, state) && state.versionReceived);

    // RX_IND: short body, wrapped descriptor and range overflow.
    resetHTT(state);
    assert(rejectedAs(htt(httFrame(47, 1), state), "htt-rx-ind-short"));
    auto ind = httFrame(48, 1);
    assert(!htt(ind, state) && state.rxMode == 1);
    ind[15] = 1; // one range the body cannot hold
    assert(rejectedAs(htt(ind, state), "htt-rx-ind-length"));
    ind = httFrame(48, 1);
    Ath10k::htcWriteLE16(ind.data() + 52, 0xffff); // descriptor offset wraps past end
    assert(rejectedAs(htt(ind, state), "htt-rx-ind-length"));
    ind = httFrame(52, 1);
    ind[15] = 1;    // one range word at offset 56
    ind[56] = 0xff; // 255 MPDUs against an almost-complete ring
    state.pendingMPDUs = Ath10k::kHTTRxPosted - 10;
    assert(rejectedAs(htt(ind, state), "htt-rx-ind-overflow"));

    // PADDR: zero count, span, ownership, duplicate and ring pressure.
    resetHTT(state);
    assert(rejectedAs(htt(httPaddr({}), state), "htt-paddr-length"));
    auto huge = httPaddr({ { 0x1000, 1500 } });
    Ath10k::htcWriteLE16(huge.data() + 14, 257); // count does not match the body
    assert(rejectedAs(htt(huge, state), "htt-paddr-length"));
    assert(rejectedAs(htt(httPaddr({ { 0, 1500 } }), state), "htt-paddr-span"));
    assert(rejectedAs(htt(httPaddr({ { 0x1000, 16385 } }), state), "htt-paddr-span"));
    assert(rejectedAs(htt(httPaddr({ { 0x9999, 1500 } }), state), "htt-paddr-ownership"));
    assert(rejectedAs(htt(httPaddr({ { 0x1000, 1500 }, { 0x1000, 1500 } }), state), "htt-paddr-duplicate"));
    resetHTT(state);
    state.pendingMPDUs = Ath10k::kHTTRxPosted - 1;
    assert(rejectedAs(htt(httPaddr({ { 0x1000, 1500 }, { 0x2000, 1500 } }), state), "htt-paddr-overflow"));
    resetHTT(state);
    assert(!htt(httPaddr({ { 0x1000, 1500 } }), state));
    assert(state.rxMode == 2 && state.paddrIndications == 1 && state.addressPending[0]);
    // A later ordered indication would contradict the explicit ownership mode.
    assert(rejectedAs(htt(httFrame(48, 1), state), "htt-rx-mode-change"));

    // RX_FRAG, RX_PN, flush and the unsupported offload layout.
    resetHTT(state);
    assert(rejectedAs(htt(httFrame(11, 0xa), state), "htt-rx-frag-short"));
    assert(rejectedAs(htt(httFrame(12, 0xa), state), "htt-rx-frag-length"));
    auto frag = httFrame(16, 0xa);
    Ath10k::htcWriteLE16(frag.data() + 16, 4);
    assert(!htt(frag, state) && state.fragIndications == 1);
    resetHTT(state);
    frag = httFrame(20, 0xa);
    Ath10k::htcWriteLE16(frag.data() + 16, 8); // offset matches, ring is full
    state.pendingMPDUs = Ath10k::kHTTRxPosted;
    assert(rejectedAs(htt(frag, state), "htt-rx-frag-overflow"));
    frag = httFrame(16, 0xa); // descriptor length that cannot fit the record
    Ath10k::htcWriteLE16(frag.data() + 16, 0xffff);
    assert(rejectedAs(htt(frag, state), "htt-rx-frag-length"));
    resetHTT(state);
    auto pn = httFrame(8, 0x10);
    pn[11] = 17; // cipher id above the 16-entry table
    assert(rejectedAs(htt(pn, state), "htt-rx-pn-length"));
    pn = httFrame(8, 0x10);
    pn[14] = 1; // PN length beyond the record
    assert(rejectedAs(htt(pn, state), "htt-rx-pn-length"));
    assert(!htt(httFrame(8, 0x10), state) && state.pnIndications == 1);
    assert(rejectedAs(htt(httFrame(8, 0x11), state), "htt-rx-offload-layout-not-supported"));
    assert(rejectedAs(htt(httFrame(7, 2), state), "htt-rx-flush-length"));
}

// ---- beacon / probe-response IE decoder ------------------------------------

std::vector<UInt8> beaconTemplate()
{
    std::vector<UInt8> f(36, 0);
    f[0] = 0x80; // beacon
    for (UInt32 i = 4; i < 10; ++i)
        f[i] = 0xff;
    f[10] = 0x02;
    f[16] = 0x02;
    f[21] = 0x01;
    Ath10k::htcWriteLE16(f.data() + 32, 100);
    Ath10k::htcWriteLE16(f.data() + 34, 0x0401);
    const UInt8 elements[] = { 0, 4, 't', 'e', 's', 't', 3, 1, static_cast<UInt8>(Ath10k::wmiScanChannel(0)) };
    f.insert(f.end(), elements, elements + sizeof(elements));
    return f;
}
UInt32 record(Ath10k::WMIBSSCache &cache, const std::vector<UInt8> &f, UInt32 snr = 40)
{
    Ath10k::recordWMIBSS(cache, f.data(), static_cast<UInt32>(f.size()), Ath10k::wmiScanChannel(0), snr, 0);
    return cache.accepted;
}
void bssTests()
{
    static Ath10k::WMIBSSCache cache;
    cache = {};
    const UInt32 channel = Ath10k::wmiScanChannel(0);
    assert(Ath10k::wmiScanChannelAllowed(channel));
    auto frame = beaconTemplate();
    assert(record(cache, frame) == 1);
    assert(cache.count == 1 && cache.entries[0].ssidLength == 4 && cache.entries[0].advertisedChannel == channel);

    // Every truncation must be accounted for exactly once (ASan catches reads).
    static Ath10k::WMIBSSCache partial;
    for (UInt32 n = 0; n <= frame.size(); ++n) {
        partial = {};
        Ath10k::recordWMIBSS(partial, frame.data(), n, channel, 40, 0);
        const UInt32 outcomes = partial.accepted + partial.malformed + partial.ignored + partial.hiddenDropped +
                                partial.unsupportedDropped + partial.rxErrors;
        assert(outcomes == 1);
    }
    // IE length beyond the frame, and a one-byte trailing IE header.
    auto hostile = beaconTemplate();
    hostile[37] = 0xff;
    cache = {};
    assert(record(cache, hostile) == 0 && cache.rejects[Ath10k::BSSIEBounds] == 1);
    hostile = beaconTemplate();
    hostile.push_back(0);
    cache = {};
    assert(record(cache, hostile) == 0 && cache.rejects[Ath10k::BSSIEBounds] == 1);
    // SSID longer than 32 bytes, then a duplicate SSID element.
    hostile = beaconTemplate();
    hostile[37] = 33;
    hostile.insert(hostile.begin() + 38, 29, 'a');
    cache = {};
    assert(record(cache, hostile) == 0 && cache.rejects[Ath10k::BSSSSID] == 1);
    hostile = beaconTemplate();
    const UInt8 secondSSID[] = { 0, 2, 'a', 'b' };
    hostile.insert(hostile.end(), secondSSID, secondSSID + sizeof(secondSSID));
    cache = {};
    assert(record(cache, hostile) == 0 && cache.rejects[Ath10k::BSSSSID] == 1);
    // Hidden SSID is dropped, never offered for selection.
    hostile = beaconTemplate();
    hostile[37] = 0;
    hostile.erase(hostile.begin() + 38, hostile.end() - 3);
    cache = {};
    assert(record(cache, hostile) == 0 && cache.hiddenDropped == 1);
    // HT operation with the wrong length.
    hostile = beaconTemplate();
    const UInt8 badHT[] = { 61, 21, 1 };
    hostile.insert(hostile.end(), badHT, badHT + sizeof(badHT));
    hostile.resize(hostile.size() + 21, 0);
    cache = {};
    assert(record(cache, hostile) == 0 && cache.rejects[Ath10k::BSSHT] == 1);
    // A rate set larger than the 32-byte fixed array degrades, it does not overflow.
    hostile = beaconTemplate();
    const UInt8 bigRates[] = { 1, 9, 1, 2, 4, 8, 16, 32, 64, 96, 108 };
    hostile.insert(hostile.end(), bigRates, bigRates + sizeof(bigRates));
    cache = {};
    assert(record(cache, hostile) == 1 && !cache.entries[0].ratesValid);
    // Country element with an invalid (even) length.
    hostile = beaconTemplate();
    const UInt8 badCountry[] = { 7, 4, 'C', 'N', 0x20, 0 };
    hostile.insert(hostile.end(), badCountry, badCountry + sizeof(badCountry));
    cache = {};
    assert(record(cache, hostile) == 0 && cache.rejects[Ath10k::BSSIEBounds] == 1);
    // Maximum-length RSN: a 257-byte copy into the fixed WMIBSS.rsn array.
    hostile = beaconTemplate();
    hostile.push_back(48);
    hostile.push_back(255);
    hostile.resize(hostile.size() + 255, 0);
    cache = {};
    assert(record(cache, hostile) == 0 && cache.unsupportedDropped == 1);
    // Firmware RX errors are counted without failing the WMI transaction.
    cache = {};
    Ath10k::recordWMIBSS(cache, frame.data(), static_cast<UInt32>(frame.size()), channel, 40, 0x01);
    assert(cache.accepted == 0 && cache.rxErrors == 1);

    // Cache capacity: a weaker 65th BSS is refused, a stronger one evicts.
    cache = {};
    for (UInt32 i = 0; i < Ath10k::kWMIBSSMax; ++i) {
        auto entry = beaconTemplate();
        entry[21] = static_cast<UInt8>(i + 1);
        record(cache, entry, 2000 + i);
    }
    assert(cache.count == Ath10k::kWMIBSSMax);
    auto extra = beaconTemplate();
    extra[21] = 0x7f;
    record(cache, extra, 10);
    assert(cache.count == Ath10k::kWMIBSSMax && cache.overflow == 1);
    record(cache, extra, 5000);
    assert(cache.count == Ath10k::kWMIBSSMax && cache.overflow == 2 && cache.entries[0].snr == 5000);
}

// ---- raw 802.11 RX normalization ------------------------------------------

void rawRXTests()
{
    std::vector<UInt8> frame(400, 0);
    // 300 metadata bytes, then the 802.11 header at offset 300.
    Ath10k::htcWriteLE32(frame.data() + 24, 40);
    Ath10k::htcWriteLE16(frame.data() + 300, 0x0008);
    UInt8 out[Ath10k::kRXAssemblyBytes] {};
    UInt32 outBytes = 0;
    assert(Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    assert(outBytes == 300 + 24 + (40 - 24 - 4));
    // Indicated length beyond the DMA buffer, below the header minimum and an
    // impossible 14-bit length are all rejected.
    Ath10k::htcWriteLE32(frame.data() + 24, 101);
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    Ath10k::htcWriteLE32(frame.data() + 24, 27);
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    Ath10k::htcWriteLE32(frame.data() + 24, 40);
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0xffff, out, outBytes));
    // Fragment bit and a non-zero sequence number are rejected.
    Ath10k::htcWriteLE16(frame.data() + 300, 0x0408);
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    Ath10k::htcWriteLE16(frame.data() + 300, 0x0008);
    Ath10k::htcWriteLE16(frame.data() + 322, 0x0011); // non-zero sequence number
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    // Encrypted frames need a CCMP cipher and a protected descriptor.
    Ath10k::htcWriteLE16(frame.data() + 322, 0);
    Ath10k::htcWriteLE16(frame.data() + 300, 0x4008);
    Ath10k::htcWriteLE32(frame.data() + 24, 48);
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    Ath10k::htcWriteLE32(frame.data() + 12, 0x60002000u);
    assert(Ath10k::normalizeRawRX(frame.data(), 400, 0, out, outBytes));
    assert(outBytes == 300 + 24 + (48 - 32 - 12));
    assert(!Ath10k::normalizeRawRX(nullptr, 400, 0, out, outBytes));
    assert(!Ath10k::normalizeRawRX(frame.data(), 400, 0, nullptr, outBytes));
}

// ---- mutation sweep -------------------------------------------------------

void mutationSweep()
{
    static Ath10k::WMIBSSCache cache;
    UInt32 seed = 0x5eed1234;
    auto beacon = beaconTemplate();
    auto ready = bootstrapFrame();
    auto ind = httFrame(52, 1);
    auto paddr = httPaddr({ { 0x1000, 1500 } });
    for (UInt32 i = 0; i < 2000; ++i) {
        for (auto *target : { &beacon, &ready, &ind, &paddr }) {
            auto mutated = *target;
            const UInt32 hits = 1 + xorshift(seed) % 3;
            for (UInt32 h = 0; h < hits; ++h)
                mutated[xorshift(seed) % mutated.size()] = static_cast<UInt8>(xorshift(seed));
            if (xorshift(seed) & 1)
                mutated.resize(xorshift(seed) % (mutated.size() + 1));
            Ath10k::WMIBootstrapState boot {};
            Ath10k::parseWMIBootstrapEvent(mutated.data(), static_cast<UInt32>(mutated.size()), 2, boot);
            Ath10k::RxSetupState state {};
            resetHTT(state);
            Ath10k::HTCCreditState credits {};
            Ath10k::parseHTTSetup(mutated.data(), static_cast<UInt32>(mutated.size()), 3, credits, state);
            cache = {};
            Ath10k::recordWMIBSS(cache, mutated.data(), static_cast<UInt32>(mutated.size()), Ath10k::wmiScanChannel(0), 32, 0);
            UInt8 out[512] {};
            UInt32 outBytes = 0;
            Ath10k::normalizeRawRX(mutated.data(), static_cast<UInt32>(mutated.size()), 0, out, outBytes);
        }
    }
}
} // namespace

int main()
{
    bootstrapTests();
    httTests();
    bssTests();
    rawRXTests();
    mutationSweep();
    return 0;
}
