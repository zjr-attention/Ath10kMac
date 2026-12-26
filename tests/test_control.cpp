#include <cassert>
#include <cstring>
#include <cstdint>
#include <memory>
#include "Ath10kWMI.hpp"
#include "../src/shared/Ath10kControl.hpp"
#include "../src/network/Ath10kAdapter.hpp"
// Native IOKit logger; the extracted handler now records protocol metadata.
inline void IOLog(const char *, ...) { }
using IOReturn = int;
constexpr int kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNotFound = 2, kIOReturnNotReady = 3, kIOReturnExclusiveAccess = 4, kIOReturnUnsupported = 5, kIOReturnNotPermitted = 6, kIOReturnBusy = 7, kIOReturnError = 8;
struct OSObject {
    virtual ~OSObject() = default;
};
struct IOUserClient : OSObject { };
#define OSDynamicCast(type, p) dynamic_cast<type *>(p)
static void clock_get_uptime(uint64_t *p) { *p = 100; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *p) { *p = t; }
class Ath10kPCIDevice : public OSObject {
public:
    Ath10k::ConnectionState _connection {};
    // IOKit allocates the production device on the heap. Keep its large
    // persistent RF caches off the host test's main() stack as well.
    std::unique_ptr<Ath10k::WMIBSSCache> _bssStorage = std::make_unique<Ath10k::WMIBSSCache>();
    Ath10k::WMIBSSCache &_wmiBSS = *_bssStorage;
    std::unique_ptr<Ath10k::WMIBSSCache> _bssPendingStorage = std::make_unique<Ath10k::WMIBSSCache>();
    Ath10k::WMIBSSCache &_wmiScanPending = *_bssPendingStorage;
    Ath10k::RegulatoryPolicy _regulatory {};
    struct {
        bool active = true, prepared = false;
    } _wmiLive;
    Ath10k::WMIScanState _wmiScan {};
    Ath10k::WMIInitState _wmiEvents {};
    struct {
        UInt8 mac[6] { 2, 1, 2, 3, 4, 5 };
        UInt32 requestedChainMask = 3;
    } _wmiInit;
    struct {
        UInt32 htCapability = 1, vhtCapability = 0, rfChains = 1;
        Ath10k::HTCCreditState credits {};
    } _wmi;
    bool _networkLinkUp = false, blocked = false;
    Ath10kNetwork::AdapterOwnership _adapterOwnership {};
    Ath10kNetwork::EthernetAdapter<> _ethernetAdapter {_adapterOwnership};
    bool inactive = false, _pmStopping = false;
    void *_wmiWorkLoop = this;
    bool isInactive() { return inactive; }
    bool networkEnabled() const { return _ethernetAdapter.networkEnabled(); }
    bool networkLinkUp() const { return _networkLinkUp; }
    bool powerIOBlocked() { return blocked; }
    IOUserClient *_controlOwner = nullptr;
    void setNetworkEnabled(bool, bool);
    static IOReturn controlAction(OSObject *, void *, void *, void *, void *);
    Ath10kPCIDevice() { _wmiScan.completed = true; _ethernetAdapter.setEnableIntent(true, false); }
    void fillControlInfo(AthControl::Response &) { }
    bool requestDeviceRestart() { return false; }
    void publishConnection() { }
    void networkLink(bool up) { _networkLinkUp = up; }
    void endWMIRuntime(const char *)
    {
        _wmiLive.active = false;
        _networkLinkUp = false;
    }
    const char *submitNetworkPacket(const UInt8 *, UInt32, bool, UInt64)
    {
        _connection.txOwned = true;
        return nullptr;
    }
};
#include "network_enable_method.inc"
#include "control_method.inc"
#ifndef ATH10K_STACK_PROBE
static void wifiIntentTests()
{
    using namespace AthControl;
    Ath10kPCIDevice d;
    IOUserClient a;
    Request r {};
    Response o {};
    auto call = [&](Operation op) {r.operation=op;return d.controlAction(&d,&a,&r,&o,nullptr); };
    auto &s = d._connection;
    s.stage = Ath10k::LinkStage::Connected;
    s.secure = true;
    s.portAuthorized = true;
    d._networkLinkUp = true;
    d._wmiScan.completed = false;
    d._controlOwner = &a;
    assert(call(WiFiEnabled) == 0 && !(o.flags & 1024) && !d._ethernetAdapter.wifiEnabled() && d._ethernetAdapter.interfaceEnabled());
    assert(!d._networkLinkUp && s.cancelRequested && !s.portAuthorized && d._wmiScan.cancelRequested);
    d.setNetworkEnabled(false, false);
    d.setNetworkEnabled(true, false);
    assert(!d.networkEnabled() && !d._networkLinkUp && s.cancelRequested);
    assert(call(Status) == 0 && !(o.flags & 1024));
    assert(call(Scan) == kIOReturnNotReady);
    r.index = 1;
    assert(call(Scan) == 0);
    d.setNetworkEnabled(false, false);
    assert(call(WiFiEnabled) == 0 && d._ethernetAdapter.wifiEnabled() && !d.networkEnabled());
    r.index = 0;
    assert(call(Status) == 0 && !(o.flags & 1024));
    d.setNetworkEnabled(true, false);
    assert(d.networkEnabled() && !d._networkLinkUp && s.cancelRequested);
    assert(call(ReceiveEAPOL) == kIOReturnNotReady);
    d._controlOwner = nullptr;
    Ath10k::resetDisconnected(s);
    d._wmiScan.completed = true;
    d.setNetworkEnabled(false, false);
    assert(d._ethernetAdapter.wifiEnabled() && !d.networkEnabled());
    assert(call(Scan) == kIOReturnNotReady);
    d.setNetworkEnabled(true, false);
    assert(call(Scan) == 0);
}
static void extensionTests()
{
    using namespace AthControl;
    Ath10kPCIDevice d;
    IOUserClient a, b;
    Request r {};
    Response o {};
    auto call = [&](Operation op, IOUserClient *who = nullptr) {r.operation=op;return d.controlAction(&d,who?who:&a,&r,&o,nullptr); };
    d.inactive = true;
    assert(call(Status) == kIOReturnNotReady);
    d.inactive = false;
    d._pmStopping = true;
    assert(call(Info) == kIOReturnNotReady);
    d._pmStopping = false;
    d._wmiWorkLoop = nullptr;
    assert(call(Scan) == kIOReturnNotReady);
    d._wmiWorkLoop = &d;
    r.index = 2;
    assert(call(Scan) == kIOReturnNotReady);
    r.index = 1;
    assert(call(Scan) == 0 && !d._wmiScan.cancelRequested);
    r.index = 0;
    r.length = 2;
    r.data[0] = 'c';
    r.data[1] = 'n';
    assert(call(Scan) == 0 && d._wmiScan.generation == 1 && d._wmiScan.id == 0xa037);
    assert(d._wmiScan.scanCountryValid && d._wmiScan.scanCountry[0] == 'C' && d._wmiScan.scanCountry[1] == 'N');
    d._wmiScan.completed = false;
    r.length = 0;
    assert(call(Scan) == kIOReturnBusy);
    d._wmiScan.attempted = true;
    assert(call(Status) == 0 && (o.flags & 256));
    r.index = 1;
    assert(call(Scan) == 0 && d._wmiScan.cancelRequested);
    r.index = 0;
    d._wmiScan.completed = true;
    auto &s = d._connection;
    s.stage = Ath10k::LinkStage::Connected;
    d._controlOwner = &a;
    s.portAuthorized = true;
    s.secure = true;
    s.securityPhase = 5;
    assert(call(Scan, &b) == kIOReturnNotPermitted);
    s.txOwned = true;
    assert(call(Scan) == kIOReturnBusy);
    s.txOwned = false;
    assert(call(Scan) == 0 && d._wmiScan.generation == 2 && s.portAuthorized);
    d._wmiScan.completed = true;
    memset(s.bssid, 0x22, 6);
    d._wmiBSS = {};
    d._wmiBSS.count = 1;
    memcpy(d._wmiBSS.entries[0].bssid, s.bssid, 6);
    d._wmiBSS.entries[0].ssid[0] = 'K';
    d._wmiBSS.entries[0].ssidLength = 1;
    s.operatingChannel = 36;
    r.index = 2;
    r.length = 2;
    r.data[0] = 'U';
    r.data[1] = 'S';
    assert(call(Scan) == 0 && d._wmiScan.generation == 3 && d._wmiScan.connectedQuick && d._wmiScan.connectedBand == 0);
    assert(d._wmiScan.scanCountryValid && d._wmiScan.scanCountry[0] == 'U' && d._wmiScan.scanCountry[1] == 'S');
    assert(d._wmiBSS.count == 1 && d._wmiBSS.entries[0].ssidLength == 1 && d._wmiBSS.entries[0].ssid[0] == 'K');
    d._wmiScan.completed = true;
    r.length = 0;
    r.index = 1;
    assert(call(SecurityHold) == 0 && s.eapolPause);
    r.index = 0;
    assert(call(SecurityHold) == 0 && !s.eapolPause && s.txWakePending);
    r.length = 56;
    r.data[48] = AthSecurity::cipherCCMP;
    r.data[49] = 1;
    memset(r.data, 0x25, 16);
    memset(r.data + 16, 0x45, 16);
    s.groupCipher = AthSecurity::cipherCCMP;
    memcpy(s.installedPair, r.data, 16);
    s.pairInstalled = true;
    assert(call(RekeyPair) == kIOReturnBadArgument);
    assert(call(RekeyGroup, &b) == kIOReturnNotPermitted);
    d._wmiScan.completed = false;
    d._wmiScan.cancelRequested = false;
    s.maintenance.step = 8;
    assert(call(RekeyGroup) == kIOReturnBusy && s.portAuthorized);
    s.maintenance.step = 0;
    s.stats.step = 2;
    assert(call(RekeyGroup) == kIOReturnBusy && s.portAuthorized);
    s.stats.step = 0;
    const auto rxEpoch = s.rxKeyEpoch;
    // 组重密钥只更新组密钥：载荷里的 TK 字段（此处故意写成非零）不得覆盖
    // 已安装的成对密钥，否则阶段机一旦调整就会装进全 0 的单播密钥。
    memset(s.temporalKey, 0x5a, sizeof(s.temporalKey));
    memset(r.data, 0xff, 16);
    assert(call(RekeyGroup) == 0 && d._wmiScan.cancelRequested && s.rekeyKind == 1 && s.securityPhase == 2 && !s.portAuthorized && s.rxKeyEpoch == rxEpoch + 1);
    assert(s.temporalKey[0] == 0x5a && s.temporalKey[15] == 0x5a);
    assert(call(RekeyGroup) == kIOReturnBusy);
    d._wmiScan.completed = true;
    s.rekeyKind = 0;
    s.portAuthorized = true;
    s.securityPhase = 5;
    memcpy(s.installedGroups[1], r.data + 16, 32);
    s.groupInstalled[1] = true;
    s.groupIndex = 1;
    assert(call(RekeyGroup) == kIOReturnBadArgument);
    memset(r.data, 0x26, 16);
    assert(call(RekeyPair) == kIOReturnNotReady); // PairKeys without delivered M3 is rejected.
    s.eapolDeliveredM3 = true;
    s.eapolDeliveredM3Replay = s.eapolM3Replay; // authenticated replay must strictly advance
    assert(call(RekeyPair) == kIOReturnNotReady);
    s.eapolDeliveredM3Replay = 19;
    assert(call(RekeyPair) == 0 && s.rekeyKind == 2 && s.rekeySkipGroup && s.securityPhase == 1);
    assert(s.eapolM3Verified && s.eapolM3Replay == 19 && !s.eapolDeliveredM3);
    r.length = 0;
    assert(call(Cancel) == 0 && s.cancelRequested && d._wmiLive.active);
}

int main()
{
    extensionTests();
    wifiIntentTests();
    // Fresh requests must reject invalid indices/lengths before mutating state.
    {
        using namespace AthControl;
        Ath10kPCIDevice x;
        IOUserClient c;
        Request q {};
        Response out {};
        auto invoke = [&](Operation op) {q.operation=op;return x.controlAction(&x,&c,&q,&out,nullptr); };
        q.length = 1;
        assert(invoke(Status) == kIOReturnBadArgument);
        assert(invoke(Scan) == kIOReturnBadArgument);
        q.length = 0;
        q.index = 1;
        assert(invoke(Info) == kIOReturnBadArgument);
        assert(invoke(Restart) == kIOReturnBadArgument);
        q.index = 0;
        x.blocked = true;
        assert(invoke(Status) == 0);
        assert(invoke(Scan) == kIOReturnNotReady);
        assert(invoke(WiFiEnabled) == kIOReturnNotReady && x.networkEnabled());
        x.blocked = false;
        x._wmiLive.active = false;
        x._wmiLive.prepared = true;
        assert(invoke(Status) == kIOReturnNotReady && !(out.flags & 1u));
        assert(invoke(Info) == 0 && invoke(Scan) == kIOReturnNotReady);
        x._wmiLive.prepared = false;
        assert(invoke(Status) == 0 && !(out.flags & 1u));
    }
    using namespace AthControl;
    Ath10kPCIDevice d;
    IOUserClient a, b;
    Request r {};
    Response o {};
    auto call = [&](Operation op, IOUserClient *who = nullptr) {if(!who)who=&a;r.operation=op;return d.controlAction(&d,who,&r,&o,nullptr); };
    r.version = 2;
    assert(call(Status) == kIOReturnBadArgument);
    r.version = version;
    assert(call(Status) == 0 && o.version == version && o.flags == (131 | 512 | 1024 | 2048));
    r.index = 0;
    assert(call(WiFiEnabled) == 0 && !d._ethernetAdapter.wifiEnabled() && d._ethernetAdapter.interfaceEnabled());
    r.index = 1;
    assert(call(WiFiEnabled) == 0 && d.networkEnabled());
    r.index = 2;
    assert(call(WiFiEnabled) == kIOReturnBadArgument);
    r.index = 0;
    assert(call(BSS) == kIOReturnNotFound);
    auto &ap = d._wmiBSS.entries[0];
    d._wmiBSS.count = 1;
    ap.bssid[0] = 2;
    ap.bssid[5] = 7;
    ap.ssid[0] = 'T';
    ap.ssidLength = 1;
    ap.capabilities = 1;
    ap.beaconInterval = 100;
    ap.rxChannel = 1;
    ap.rates[0] = 0x82;
    ap.rateCount = 1;
    assert(call(BSS) == 0 && o.length == 52 && o.data[8] == 'T');
    // Rejected candidates must not overwrite the committed connection metadata.
    {
        auto &state = d._connection;
        state.operatingChannel = 36;
        state.ap.beaconInterval = 77;
        state.txPowerHalfDbm = 18;
        r.length = 9;
        r.data[0] = 1;
        r.data[1] = 0;
        memcpy(r.data + 2, ap.bssid, 6);
        r.data[8] = 'T';
        ap.rates[0] = 0xff;
        assert(call(Connect) == kIOReturnUnsupported);
        assert(state.stage == Ath10k::LinkStage::Disabled && !d._controlOwner && state.ssidLength == 0 && state.operatingChannel == 36 && state.ap.beaconInterval == 77 && state.txPowerHalfDbm == 18);
        ap.rates[0] = 0x82;
        r.length = 0;
    }
    // Binding a supplied SSID to a hidden BSSID is explicit and preserves RSN/security checks.
    ap.hidden = true;
    ap.ssidLength = 0;
    r.index = 1;
    r.length = 9;
    r.data[0] = 1;
    memcpy(r.data + 2, ap.bssid, 6);
    r.data[8] = 'T';
    d._wmiScan.failed = true;
    assert(call(Connect) == kIOReturnNotReady);
    d._wmiScan.failed = false;
    // The connect request preempts an in-flight or cancel-pending sweep
    // (Busy + cancel issued); the app's busy-retry loop re-issues Connect.
    d._wmiScan.cancelRequested = true;
    assert(call(Connect) == kIOReturnBusy);
    d._wmiScan.cancelRequested = false;
    d._wmiScan.completed = false;
    assert(call(Connect) == kIOReturnBusy && d._wmiScan.cancelRequested);
    d._wmiScan.cancelRequested = false;
    d._wmiScan.completed = true;
    assert(call(Connect) == 0 && d._connection.hiddenSSID);
    d._controlOwner = nullptr;
    Ath10k::resetDisconnected(d._connection);
    ap.hidden = false;
    ap.ssidLength = 1;
    r.index = 0;
    r.length = 9;
    r.data[0] = 1;
    memcpy(r.data + 2, ap.bssid, 6);
    r.data[8] = 'T';
    assert(call(Connect) == 0 && d._controlOwner == &a);
    assert(call(Connect, &b) == kIOReturnExclusiveAccess);
    r.length = 0;
    assert(call(Abort, &b) == kIOReturnNotPermitted);
    d._connection.stage = Ath10k::LinkStage::Connected;
    d._connection.secure = true;
    d._connection.groupCipher = AthSecurity::cipherCCMP;
    assert(call(ReceiveEAPOL) == kIOReturnNotReady);
    auto &s = d._connection;
    s.eapolCount = 1;
    s.eapolLength[0] = 20;
    s.eapolFrames[0][0] = 42;
    assert(call(ReceiveEAPOL) == 0 && o.length == 20 && o.data[0] == 42 && s.eapolFrames[0][0] == 0);
    assert(!s.eapolDeliveredM3 && !s.eapolM3Verified);
    r.length = 55;
    assert(call(InstallKeys) == kIOReturnBadArgument);
    r.length = 56;
    r.data[48] = AthSecurity::cipherCCMP;
    r.data[49] = 4;
    assert(call(InstallKeys) == kIOReturnBadArgument);
    // GTK 索引 0 保留给 pairwise key：1..3 之外必须拒绝。
    r.data[49] = 0;
    assert(call(InstallKeys) == kIOReturnBadArgument);
    r.data[49] = 1;
    r.data[50] = 9;
    assert(call(InstallKeys) == kIOReturnNotReady); // no MIC-verified M3 delivery

    // A structurally valid M3 is only a delivery candidate, not trusted state.
    auto queueKey = [&](UInt16 keyInfo, UInt64 replay) {
        s.eapolWrite = s.eapolRead;
        UInt8 *f = s.eapolFrames[s.eapolWrite];
        memset(f, 0, 113);
        memcpy(f, s.bssid, 6);
        memcpy(f + 6, s.local, 6);
        f[12] = 0x88; f[13] = 0x8e;
        f[14] = 2; f[15] = 3; f[16] = 0; f[17] = 95; f[18] = 2;
        f[19] = static_cast<UInt8>(keyInfo >> 8); f[20] = static_cast<UInt8>(keyInfo);
        for (unsigned i = 0; i < 8; ++i) f[23 + i] = static_cast<UInt8>(replay >> (56 - i * 8));
        s.eapolLength[s.eapolWrite] = 113;
        s.eapolWrite = (s.eapolWrite + 1) % 4;
        ++s.eapolCount;
    };
    queueKey(0x13ca, 6);
    r.length = 0;
    assert(call(ReceiveEAPOL) == 0 && s.eapolDeliveredM3 && s.eapolDeliveredM3Replay == 6);
    assert(call(ReceiveEAPOL) == kIOReturnNotReady && !s.eapolDeliveredM3); // empty poll expires token
    queueKey(0x13ca, 7);
    assert(call(ReceiveEAPOL) == 0 && s.eapolDeliveredM3 && s.eapolDeliveredM3Replay == 7);
    assert(!s.eapolM3Verified && s.eapolM3Replay == 0);
    r.length = 56;
    assert(call(InstallKeys) == 0 && s.securityPhase == 1 && s.groupPN[0] == 9);
    assert(s.eapolM3Verified && s.eapolM3Replay == 7 && !s.eapolDeliveredM3);
    assert(call(InstallKeys) == kIOReturnBadArgument);
    r.length = 0;
    assert(call(Authorize) == kIOReturnNotReady);
    s.securityPhase = 3;
    s.lastTxEAPOL = true;
    s.txComplete = true;
    s.txOwned = true;
    assert(call(Authorize) == kIOReturnNotReady);
    s.txOwned = false;
    s.txStatus = 1;
    assert(call(Authorize) == kIOReturnNotReady);
    s.txStatus = 0;
    s.eapolTxKeyInfo = 0x010a; // M2 has MIC but is not M4.
    s.eapolTxReplay = 7;
    assert(call(Authorize) == kIOReturnNotReady);
    s.eapolTxKeyInfo = 0x030a;
    s.eapolTxReplay = 6;
    assert(call(Authorize) == kIOReturnNotReady);
    s.eapolTxReplay = 7;
    assert(call(Authorize) == 0 && s.authorizeRequested);
    // 构造一个形状合法的 EAPOL-Key（RSN 描述符、无 Ack、带 MIC 位）。
    auto buildEapol = [&](UInt16 keyInfo, UInt64 replay) {
        r = {};
        memset(r.data, 0, 512);
        memcpy(r.data, s.bssid, 6);
        memcpy(r.data + 6, s.local, 6);
        r.data[12] = 0x88;
        r.data[13] = 0x8e;
        r.data[14] = 2;
        r.data[15] = 3;
        r.data[18] = 2;
        r.length = 113;
        const UInt32 body = r.length - 18;
        // 802.1X 长度字段是大端。
        r.data[16] = static_cast<UInt8>(body >> 8);
        r.data[17] = static_cast<UInt8>(body & 0xff);
        r.data[19] = static_cast<UInt8>(keyInfo >> 8); // Key Information 是大端
        r.data[20] = static_cast<UInt8>(keyInfo & 0xff);
        for (unsigned i = 0; i < 8; ++i)
            r.data[23 + i] = static_cast<UInt8>((replay >> (8 * (7 - i))) & 0xff);
    };
    // 截断的 EAPOL 仍按参数错误拒绝；Ack 位属于 AP 侧语义，也必须拒绝。
    r = {};
    r.length = 18;
    r.data[12] = 0x88;
    r.data[13] = 0x8e;
    assert(call(SendEAPOL) == kIOReturnBadArgument);
    buildEapol(0x038a, 7);
    assert(call(SendEAPOL) == kIOReturnBadArgument);
    buildEapol(0x030a, 7);
    const unsigned installingPhases[] = { 1, 2, 4 };
    for (unsigned phase : installingPhases) {
        s.securityPhase = phase;
        assert(call(SendEAPOL) == kIOReturnNotReady && !s.txOwned);
    }
    s.securityPhase = 5;
    s.rekeyKind = 1;
    assert(call(SendEAPOL) == kIOReturnNotReady && !s.txOwned);
    s.rekeyKind = 0;
    s.securityPhase = 3;
    s.maintenance.step = 8;
    assert(call(SendEAPOL) == kIOReturnBusy && !s.txOwned && d._wmiLive.active);
    s.maintenance.step = 0;
    assert(call(SendEAPOL) == 0 && s.txOwned && s.eapolTxKeyInfo == 0x030a && s.eapolTxReplay == 7);
    d.controlAction(&d, &b, nullptr, nullptr, nullptr);
    assert(d._wmiLive.active);
    r.length = 0;
    assert(call(Disconnect, &b) == kIOReturnNotPermitted);
    s.portAuthorized = false;
    assert(call(Disconnect) == kIOReturnBusy);
    s.portAuthorized = true;
    s.txOwned = false;
    assert(call(Disconnect) == 0 && d._wmiLive.active && !d._networkLinkUp);
    assert(call(Status) == 0 && (o.flags & 64) && (o.flags & 128));
    r.length = 9;
    assert(call(Connect, &b) == kIOReturnBusy);
    d.controlAction(&d, &a, nullptr, nullptr, nullptr);
    assert(d._wmiLive.active && !d._controlOwner);
    // The production service releases ownership only after firmware teardown.
    Ath10k::resetDisconnected(s);
    r = {};
    r.length = 9;
    r.data[0] = 1;
    memcpy(r.data + 2, ap.bssid, 6);
    r.data[8] = 'T';
    assert(call(Connect, &b) == 0 && d._controlOwner == &b);
    d.controlAction(&d, &b, nullptr, nullptr, nullptr);
    assert(d._wmiLive.active && !d._controlOwner && s.cancelRequested);
}

#endif // ATH10K_STACK_PROBE
