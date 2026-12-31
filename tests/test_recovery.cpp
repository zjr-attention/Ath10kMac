#include <cassert>
#include <cstring>
#include "Ath10kWMI.hpp"
#include "Ath10kPower.hpp"
#include "Ath10kRecoveryPolicy.hpp"
#include "../src/shared/Ath10kControl.hpp"
using IOReturn = int;
constexpr unsigned kIOServiceRequired = 1, kIOServiceSynchronous = 2;
constexpr int kIOReturnSuccess = 0, kIOReturnNotReady = 3, kIOReturnBadArgument = 4;
struct IOUserClient { };
class Ath10kPCIDevice;
using OSObject = Ath10kPCIDevice;
#define OSDynamicCast(type, p) (p)
// 重建策略状态在生产 KEXT 中只有一处定义；host 测试自己提供一个副本。
static UInt64 mockNowMs = 1000;
namespace Ath10k {
RecoveryPolicy g_recoveryPolicy;
UInt64 uptimeNS() { return mockNowMs * 1000000u; }
}
struct Gate {
    bool inside = false;
    unsigned actions = 0;
    template <class F, class D>
    int runAction(F f, D *d, void *c = nullptr, void *r = nullptr, void *o = nullptr)
    {
        assert(!inside);
        inside = true;
        ++actions;
        int result = f(d, c, r, o, nullptr);
        inside = false;
        return result;
    }
};
struct MockProvider {
    const char *phase = "initial", *detail = "initial";
    unsigned writes = 0;
    void setProperty(const char *key, const char *value)
    {
        ++writes;
        if (!strcmp(key, "Ath10kRecoveryPhase"))
            phase = value;
        if (!strcmp(key, "Ath10kRecoveryDetail"))
            detail = value;
    }
};
class Ath10kPCIDevice {
public:
    Ath10k::PowerState _power {};
    bool _systemSuspended = false, _reprobeRequested = false, _dmaQuarantine = false, inactive = false, _pmStopping = false;
    UInt32 _restartTerminationFailures = 0, reportedFailures = 0;
    bool _restartPolicyCharged = false;
    bool reportedFailure = false;
    const char *reportedRuntime = "active", *reportedError = "none";
    MockProvider provider;
    MockProvider *_pci = &provider;
    bool terminateOK = true, resetQuarantines = false, sleepDuringReset = false, sleepDuringTerminate = false;
    bool quarantineDuringTerminate = false, stopDuringTerminate = false, duplicateDuringTerminate = false;
    unsigned resets = 0, terminations = 0, options = 0, refs = 1;
    Gate gate;
    Gate *_wmiWorkLoop = &gate;
    Gate *getWorkLoop() { return &gate; }
    struct {
        bool active = true, prepared = false;
        const char *status = "active";
    } _wmiLive;
    Ath10k::WMIScanState _wmiScan {};
    Ath10k::ConnectionState _connection {};
    Ath10k::RegulatoryPolicy _regulatory {};
    unsigned powerBlock = 0;
    bool powerIOBlocked() { return powerBlock != 0; }
    bool powerRestartAllowed() { return powerBlock == 2; }
    bool requestDeviceRestart();
    void fillControlInfo(AthControl::Response &);
    static IOReturn controlRestartFailed(OSObject *, void *, void *, void *, void *);
    IOReturn controlRequest(IOUserClient *, const AthControl::Request *, AthControl::Response *);
    bool isInactive() { return inactive; }
    void retain() { ++refs; }
    void release() { --refs; }
    void setProperty(const char *key, bool value)
    {
        assert(gate.inside);
        assert(!strcmp(key, "Ath10kRestartTerminationFailed"));
        reportedFailure = value;
    }
    void setProperty(const char *key, UInt32 value, unsigned bits)
    {
        assert(gate.inside && bits == 32);
        assert(!strcmp(key, "Ath10kRestartTerminationFailures"));
        reportedFailures = value;
    }
    void setProperty(const char *key, const char *value)
    {
        assert(gate.inside);
        if (!strcmp(key, "Ath10kWMIRuntimeStatus"))
            reportedRuntime = value;
        else if (!strcmp(key, "Ath10kConnectionError"))
            reportedError = value;
        else
            assert(false);
    }
    static int controlAction(OSObject *d, void *, void *input, void *output, void *)
    {
        assert(d->gate.inside);
        if (d->inactive || d->_pmStopping || !d->_wmiWorkLoop)
            return kIOReturnNotReady;
        auto *r = static_cast<AthControl::Request *>(input);
        auto *o = static_cast<AthControl::Response *>(output);
        if (r->operation == AthControl::Restart)
            return d->requestDeviceRestart() ? 0 : kIOReturnNotReady;
        d->fillControlInfo(*o);
        return 0;
    }
    void endWMIRuntime(const char *reason)
    {
        assert(gate.inside && _wmiLive.active);
        ++resets;
        _wmiLive.active = false;
        _wmiLive.prepared = false;
        _wmiLive.status = reason;
        if (_connection.stage != Ath10k::LinkStage::Disabled) {
            _connection.stage = Ath10k::LinkStage::Failed;
            _connection.error = reason;
        }
        Ath10k::wipeConnectionSecrets(_connection);
        if (resetQuarantines)
            _dmaQuarantine = true;
        if (sleepDuringReset)
            powerBlock = 1;
    }
    bool terminate(unsigned flags)
    {
        assert(!gate.inside && refs == 2 && _reprobeRequested);
        ++terminations;
        options = flags;
        if (duplicateDuringTerminate) {
            AthControl::Request r {};
            r.operation = AthControl::Restart;
            AthControl::Response o {};
            IOUserClient c;
            assert(controlRequest(&c, &r, &o) == kIOReturnNotReady && refs == 2 && _reprobeRequested);
        }
        if (sleepDuringTerminate) {
            _systemSuspended = true;
            powerBlock = 1;
            _power.needsRestart = true;
            _power.dmaIsolated = true;
            _wmiLive.status = "suspended-quiesced";
            provider.phase = "suspended-quiesced";
        }
        if (quarantineDuringTerminate) {
            _dmaQuarantine = true;
            _wmiLive.status = "pm-quarantined";
            provider.phase = "pm-quarantined";
        }
        if (stopDuringTerminate) {
            inactive = true;
            _pmStopping = true;
            _wmiWorkLoop = nullptr;
            _pci = nullptr;
            provider.phase = "stop-started";
        }
        return terminateOK;
    }
};
#include "recovery_methods.inc"
int main()
{
    AthControl::Request request {};
    request.operation = AthControl::Restart;
    AthControl::Response response {};
    IOUserClient client;
    auto restart = [&](Ath10kPCIDevice &d) { return d.controlRequest(&client, &request, &response); };
    // 重建预算跨实例共享（真实重建会重新匹配设备），每个场景单独复位。
    auto resetPolicy = []() {
        Ath10k::g_recoveryPolicy = Ath10k::RecoveryPolicy {};
        mockNowMs = 1000;
    };
    resetPolicy();
    Ath10kPCIDevice preparing;
    preparing._wmiLive.active = false;
    preparing._wmiLive.prepared = true;
    assert(restart(preparing) == kIOReturnNotReady && !preparing.resets && !preparing.terminations);
    resetPolicy();
    Ath10kPCIDevice asleep;
    asleep._systemSuspended = true;
    assert(restart(asleep) == kIOReturnNotReady && !asleep.resets && !asleep.terminations);
    resetPolicy();
    Ath10kPCIDevice waiting;
    waiting.powerBlock = 1;
    assert(restart(waiting) == kIOReturnNotReady && !waiting.resets && !waiting.terminations);
    resetPolicy();
    Ath10kPCIDevice woke;
    woke.powerBlock = 2;
    woke._power.needsRestart = true;
    assert(restart(woke) == 0 && woke.terminations == 1);
    resetPolicy();
    Ath10kPCIDevice stuck;
    stuck.resetQuarantines = true;
    assert(restart(stuck) == kIOReturnNotReady && stuck.resets == 1 && !stuck.terminations);
    resetPolicy();
    Ath10kPCIDevice good;
    assert(restart(good) == 0 && good.resets == 1 && good.terminations == 1 && good.options == kIOServiceRequired && good._reprobeRequested && good.refs == 1);
    assert(!(good.options & kIOServiceSynchronous));
    assert(restart(good) == kIOReturnNotReady && good.terminations == 1 && good.refs == 1);
    resetPolicy();
    Ath10kPCIDevice rejected;
    rejected.terminateOK = false;
    rejected.duplicateDuringTerminate = true;
    rejected._connection.stage = Ath10k::LinkStage::Connected;
    rejected._connection.portAuthorized = true;
    rejected._connection.pairInstalled = true;
    memset(rejected._connection.temporalKey, 0x5a, sizeof(rejected._connection.temporalKey));
    assert(restart(rejected) == kIOReturnNotReady && !rejected._reprobeRequested && rejected.refs == 1);
    assert(rejected.gate.actions == 3 && rejected.terminations == 1 && rejected.resets == 1 && rejected._restartTerminationFailures == 1);
    assert(!rejected._wmiLive.active && !rejected._wmiLive.prepared && !rejected._connection.portAuthorized && !rejected._connection.pairInstalled);
    for (auto byte : rejected._connection.temporalKey)
        assert(!byte);
    assert(rejected.reportedFailure && rejected.reportedFailures == 1 && !strcmp(rejected.provider.phase, "restart-terminate-failed"));
    assert(!strcmp(rejected._wmiLive.status, "restart-terminate-failed") && !strcmp(rejected._connection.error, "restart-terminate-failed"));
    assert(!strcmp(rejected.reportedRuntime, rejected._wmiLive.status) && !strcmp(rejected.reportedError, rejected._connection.error));
    assert(!rejected._power.needsRestart && !rejected._power.dmaIsolated && rejected.powerBlock == 0 && !rejected._dmaQuarantine);
    AthControl::Request info {};
    info.operation = AthControl::Info;
    assert(rejected.controlRequest(&client, &info, &response) == 0 && Ath10k::wmiReadLE32(response.data + 28) == 0);
    assert(restart(rejected) == kIOReturnNotReady && rejected._restartTerminationFailures == 2 && rejected.resets == 1 && rejected.terminations == 2);
    rejected.terminateOK = true;
    assert(restart(rejected) == 0 && rejected._reprobeRequested && rejected.resets == 1 && rejected.terminations == 3 && !rejected.reportedFailure && rejected.reportedFailures == 2);
    resetPolicy();
    Ath10kPCIDevice alreadyQuarantined;
    alreadyQuarantined._dmaQuarantine = true;
    assert(restart(alreadyQuarantined) == kIOReturnNotReady && !alreadyQuarantined.resets && !alreadyQuarantined.terminations);
    resetPolicy();
    Ath10kPCIDevice resetSleep;
    resetSleep.sleepDuringReset = true;
    assert(restart(resetSleep) == kIOReturnNotReady && resetSleep.resets == 1 && !resetSleep.terminations && !resetSleep._reprobeRequested);
    resetPolicy();
    Ath10kPCIDevice wakeRejected;
    wakeRejected._wmiLive.active = false;
    wakeRejected.powerBlock = 2;
    wakeRejected._power.needsRestart = true;
    wakeRejected._power.dmaIsolated = true;
    wakeRejected.terminateOK = false;
    assert(restart(wakeRejected) == kIOReturnNotReady && wakeRejected.reportedFailure && !wakeRejected._reprobeRequested && wakeRejected._power.needsRestart && wakeRejected._power.dmaIsolated && wakeRejected.powerBlock == 2 && !wakeRejected.resets);
    wakeRejected.terminateOK = true;
    assert(restart(wakeRejected) == 0 && wakeRejected._reprobeRequested && wakeRejected.terminations == 2);
    resetPolicy();
    Ath10kPCIDevice sleepRejected;
    sleepRejected.terminateOK = false;
    sleepRejected.sleepDuringTerminate = true;
    assert(restart(sleepRejected) == kIOReturnNotReady && sleepRejected.reportedFailure && !sleepRejected._reprobeRequested && sleepRejected._systemSuspended && sleepRejected._power.dmaIsolated);
    assert(!strcmp(sleepRejected.provider.phase, "suspended-quiesced") && !strcmp(sleepRejected._wmiLive.status, "suspended-quiesced"));
    assert(restart(sleepRejected) == kIOReturnNotReady && sleepRejected.terminations == 1);
    resetPolicy();
    Ath10kPCIDevice quarantineRejected;
    quarantineRejected.terminateOK = false;
    quarantineRejected.quarantineDuringTerminate = true;
    assert(restart(quarantineRejected) == kIOReturnNotReady && quarantineRejected.reportedFailure && quarantineRejected._dmaQuarantine && !quarantineRejected._reprobeRequested);
    assert(!strcmp(quarantineRejected.provider.phase, "pm-quarantined") && restart(quarantineRejected) == kIOReturnNotReady && quarantineRejected.terminations == 1);
    resetPolicy();
    Ath10kPCIDevice stopped;
    stopped.terminateOK = false;
    stopped.stopDuringTerminate = true;
    assert(restart(stopped) == kIOReturnNotReady && stopped.gate.actions == 2 && stopped._reprobeRequested && stopped.refs == 1 && !stopped.reportedFailure);
    assert(stopped.provider.writes == 2 && !strcmp(stopped.provider.phase, "stop-started") && restart(stopped) == kIOReturnNotReady);
    resetPolicy();
    Ath10kPCIDevice stopping;
    stopping._pmStopping = true;
    assert(restart(stopping) == kIOReturnNotReady && !stopping.resets && !stopping.terminations);
    resetPolicy();
    Ath10kPCIDevice noRuntimeGate;
    noRuntimeGate._wmiWorkLoop = nullptr;
    assert(restart(noRuntimeGate) == kIOReturnNotReady && !noRuntimeGate.resets && !noRuntimeGate.terminations);
    // P0-02 受控重建：预算有上限、两次重建之间有冷却窗口，用尽后 fail-closed。
    resetPolicy();
    Ath10kPCIDevice firstRebuild;
    assert(restart(firstRebuild) == 0 && Ath10k::g_recoveryPolicy.restarts == 1 && firstRebuild.terminations == 1);
    Ath10kPCIDevice cooldown;
    assert(restart(cooldown) == kIOReturnNotReady && !cooldown.resets && !cooldown.terminations);
    assert(!strcmp(cooldown.provider.phase, "recovery-cooldown"));
    mockNowMs += Ath10k::kRecoveryCooldownMs;
    Ath10kPCIDevice secondRebuild;
    assert(restart(secondRebuild) == 0 && Ath10k::g_recoveryPolicy.restarts == 2 && !Ath10k::g_recoveryPolicy.exhausted);
    mockNowMs += Ath10k::kRecoveryCooldownMs;
    Ath10kPCIDevice lastRebuild;
    assert(restart(lastRebuild) == 0 && Ath10k::g_recoveryPolicy.restarts == Ath10k::kRecoveryMaxRestarts);
    assert(Ath10k::g_recoveryPolicy.exhausted && lastRebuild.terminations == 1);
    mockNowMs += Ath10k::kRecoveryCooldownMs;
    Ath10kPCIDevice exhausted;
    assert(restart(exhausted) == kIOReturnNotReady && !exhausted.resets && !exhausted.terminations);
    assert(!strcmp(exhausted.provider.phase, "recovery-exhausted"));
    resetPolicy();
    auto &s = good._connection;
    s.ssidLength = 3;
    memcpy(s.ssid, "abc", 3);
    s.operatingChannel = 36;
    s.width = 80;
    s.nss = 2;
    s.signalDbm = -50;
    s.rxBytes = UINT64_C(0x123456789abcdef0);
    good._wmiScan.generation = 10;
    good.fillControlInfo(response);
    assert(response.length == 120 && response.data[32] == 3 && !memcmp(response.data + 33, "abc", 3));
    assert(Ath10k::wmiReadLE32(response.data + 4) == 10 && int32_t(Ath10k::wmiReadLE32(response.data + 12)) == -50);
    assert(!strcmp(reinterpret_cast<char *>(response.data + 68), "1.0.16"));
    assert(Ath10k::wmiReadLE32(response.data) & 512);
    assert(Ath10k::wmiReadLE32(response.data + 112) == 0x9abcdef0u);
    assert(Ath10k::wmiReadLE32(response.data + 116) == 0x12345678u);
    good._wmiScan.completed = true;
    good._wmiScan.failed = true;
    good._wmiScan.cancelRequested = true;
    good._wmiScan.started = true;
    good.fillControlInfo(response);
    assert(Ath10k::wmiReadLE32(response.data + 108) == 15);
    good._wmiScan.failed = false;
    good._wmiScan.cancelRequested = false;
    good.fillControlInfo(response);
    assert(Ath10k::wmiReadLE32(response.data + 108) == 9);
}
