#include "Ath10kDebug.hpp"
#include "Ath10kPCIDevice.hpp"
#include "Ath10kUserClient.hpp"
#include "../wireless/Ath10kStationEngine.hpp"
#include <IOKit/IOLib.h>
#include <kern/task.h>
#define super IOUserClient
OSDefineMetaClassAndStructors(Ath10kUserClient, IOUserClient)
    // The menu-bar App runs as the logged-in user. This intentionally grants
    // that user session access; it does not distinguish trusted and untrusted
    // same-user executables. externalMethod separately pins calls to openingTask.
    static bool athControlAllowed(task_t task)
{
    return task && (IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeLocalUser) == kIOReturnSuccess || IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) == kIOReturnSuccess);
}
// Optional deployment hardening (Ath10kControlAdminOnly). Enabling it requires
// the client to run with administrator privilege; the shipped GUI App does not.
static bool athControlAllowed(task_t task, bool adminOnly)
{
    if (adminOnly)
        return task && IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
    return athControlAllowed(task);
}
bool Ath10kUserClient::initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties)
{
    if (!athControlAllowed(task, requireAdministrator) || !super::initWithTask(task, security, type, properties))
        return false;
    openingTask = task;
    task_reference(openingTask);
    return true;
}
void Ath10kUserClient::free()
{
    if (openingTask) {
        task_deallocate(openingTask);
        openingTask = nullptr;
    }
    super::free();
}
bool Ath10kUserClient::start(IOService *p)
{
    device = OSDynamicCast(Ath10kPCIDevice, p);
    return device && super::start(p);
}
void Ath10kUserClient::stop(IOService *p)
{
    if (device) {
        device->closeControl(this);
        device = nullptr;
    }
    super::stop(p);
}
IOReturn Ath10kUserClient::clientClose()
{
    if (device)
        device->closeControl(this);
    terminate();
    return kIOReturnSuccess;
}
IOReturn Ath10kUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *)
{
    if (!device || isInactive())
        return kIOReturnNotAttached;
    if (selector || !a || a->structureInputSize != sizeof(AthControl::Request) || a->structureOutputSize != sizeof(AthControl::Response) || !a->structureInput || !a->structureOutput || a->scalarInputCount || a->scalarOutputCount || a->structureInputDescriptor || a->structureOutputDescriptor)
        return kIOReturnBadArgument;
    // Authentication at open is not enough for a port transferred to another process.
    if (current_task() != openingTask || !athControlAllowed(openingTask, requireAdministrator))
        return kIOReturnNotPrivileged;
    return device->controlRequest(this, static_cast<const AthControl::Request *>(a->structureInput), static_cast<AthControl::Response *>(a->structureOutput));
}
IOReturn Ath10kPCIDevice::newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
{
    if (type != AthControl::clientType)
        return IOEthernetController::newUserClient(task, security, type, properties, out);
    if (!athControlAllowed(task, _controlAdminOnly))
        return kIOReturnNotPrivileged;
    auto *client = new Ath10kUserClient;
    if (!client)
        return kIOReturnNoMemory;
    // 控制端口是用户态唯一的特权入口：同一时刻只允许一个客户端。第二个
    // 进程既不能与持有者竞争连接/密钥状态，也不能借端口读取别人的 EAPOL。
    if (!claimControlPort(client)) {
        client->release();
        return _controlPortLock ? kIOReturnExclusiveAccess : kIOReturnNotReady;
    }
    // Bind the configured policy before initWithTask and retain it for every
    // later externalMethod privilege re-check.
    client->setRequireAdministrator(_controlAdminOnly);
    if (!client->initWithTask(task, security, type, properties)) {
        client->release();
        releaseControlPort(client);
        return kIOReturnError;
    }
    client->setProperty("IOUserClientDefaultLocking", kOSBooleanTrue);
    if (!client->attach(this)) {
        client->release();
        releaseControlPort(client);
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        releaseControlPort(client);
        return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
}
bool Ath10kPCIDevice::claimControlPort(IOUserClient *client)
{
    if (!_controlPortLock || !client)
        return false;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_controlPortLock);
    const bool claimed = _controlPortOwner == nullptr;
    if (claimed)
        _controlPortOwner = client;
    IOSimpleLockUnlockEnableInterrupt(_controlPortLock, state);
    return claimed;
}
void Ath10kPCIDevice::releaseControlPort(IOUserClient *client)
{
    if (!_controlPortLock || !client)
        return;
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_controlPortLock);
    if (_controlPortOwner == client)
        _controlPortOwner = nullptr;
    IOSimpleLockUnlockEnableInterrupt(_controlPortLock, state);
}
bool Ath10kPCIDevice::requestDeviceRestart()
{
    if (isInactive() || _pmStopping || _systemSuspended || _reprobeRequested || !_pci || _dmaQuarantine || (powerIOBlocked() && !powerRestartAllowed()))
        return false;
    // Prepared is not a failed runtime: the deferred worker still owns
    // initialization. Do not terminate it from a wake/status poll.
    if (_wmiLive.prepared && !_wmiLive.active)
        return false;
    // P0-02 受控重建：重建会复位目标、重载固件并重建 CE/HTT 环，所以必须有
    // 次数上限和冷却窗口，固件反复崩溃时不能无限重建。预算在本实例受理时扣除；
    // 若 IOService termination 失败，运行时已经停止且没有发生 rematch，重试
    // termination 不应再等冷却或重复扣预算。
    const UInt64 nowMs = Ath10k::uptimeNS() / 1000000u;
    if (!_restartPolicyCharged) {
        UInt64 waitMs = 0;
        if (!Ath10k::recoveryRestartAllowed(Ath10k::g_recoveryPolicy, nowMs, waitMs)) {
            const char *refusal = Ath10k::recoveryRefusal(Ath10k::g_recoveryPolicy);
            ATH10K_LOG_WARN_RL("pm", 64, "restart-refused reason=%s restarts=%u wait-ms=%llu",
                               refusal, Ath10k::g_recoveryPolicy.restarts, static_cast<unsigned long long>(waitMs));
            ATH10K_DIAG_PROP_AT(*_pci, "Ath10kRecoveryPhase", refusal);
            ATH10K_DIAG_PROP_AT(*_pci, "Ath10kRecoveryDetail",
                                Ath10k::g_recoveryPolicy.exhausted
                                    ? "Consecutive rebuild budget exhausted; reboot required"
                                    : "Rebuild requested inside the recovery cooldown window");
            return false;
        }
    }
    if (_wmiLive.active)
        endWMIRuntime("app-restart-requested");
    // A priority sleep notification can block I/O before taking this gate.
    // Do not request termination if it arrived during quiescence.
    if (_dmaQuarantine || (powerIOBlocked() && !powerRestartAllowed()))
        return false;
    _reprobeRequested = true;
    if (!_restartPolicyCharged) {
        Ath10k::recoveryNoteRestartAccepted(Ath10k::g_recoveryPolicy, nowMs);
        _restartPolicyCharged = true;
    }
    ATH10K_DIAG_PROP("Ath10kRestartTerminationFailed", false);
    ATH10K_DIAG_PROP_AT(*_pci, "Ath10kRecoveryPhase", "restart-requested");
    ATH10K_DIAG_PROP_AT(*_pci, "Ath10kRecoveryDetail", "App requested guarded driver termination and PCI rematch");
    // Only prepare under the hardware gate. IOService termination runs after
    // runAction returns, so stop() can never release a currently executing gate.
    return true;
}
IOReturn Ath10kPCIDevice::controlRestartFailed(OSObject *owner, void *, void *, void *, void *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self)
        return kIOReturnBadArgument;
    // A concurrent stop may already own the teardown/rematch. Never access
    // its provider or change its decision after the service becomes inactive.
    if (self->isInactive() || self->_pmStopping || !self->_pci || !self->_reprobeRequested)
        return kIOReturnNotReady;
    self->_reprobeRequested = false;
    ++self->_restartTerminationFailures;
    ATH10K_DIAG_PROP_AT(*self, "Ath10kRestartTerminationFailed", true);
    ATH10K_DIAG_PROP_AT(*self, "Ath10kRestartTerminationFailures", self->_restartTerminationFailures, 32);
    // The old runtime was stopped before terminate(). Keep it stopped; a
    // later Restart can retry termination without another reset. Do not set
    // PowerState::needsRestart: PM teardown interprets it as a sleep handoff
    // with independently verified DMA isolation. Preserve PM/quarantine state.
    if (!self->_systemSuspended && !self->_dmaQuarantine && (!self->powerIOBlocked() || self->powerRestartAllowed())) {
        self->_wmiLive.status = "restart-terminate-failed";
        self->_connection.error = "restart-terminate-failed";
        self->setProperty("Ath10kWMIRuntimeStatus", self->_wmiLive.status);
        ATH10K_DIAG_PROP_AT(*self, "Ath10kConnectionError", self->_connection.error);
        ATH10K_DIAG_PROP_AT(*self->_pci, "Ath10kRecoveryPhase", "restart-terminate-failed");
        ATH10K_DIAG_PROP_AT(*self->_pci, "Ath10kRecoveryDetail", "Runtime stopped; IOService termination refused; guarded retry required");
    }
    return kIOReturnSuccess;
}
void Ath10kPCIDevice::fillControlInfo(AthControl::Response &o)
{
    Ath10k::htcWriteLE32(o.data, 0x2ff | (_regulatory.stationDFS ? 256u : 0u));
    Ath10k::htcWriteLE32(o.data + 4, _wmiScan.generation);
    Ath10k::htcWriteLE32(o.data + 8, _connection.operatingChannel);
    Ath10k::htcWriteLE32(o.data + 12, static_cast<UInt32>(_connection.signalDbm));
    Ath10k::htcWriteLE32(o.data + 16, _connection.width);
    Ath10k::htcWriteLE32(o.data + 20, _connection.nss);
    Ath10k::htcWriteLE32(o.data + 24, _connection.securityGeneration);
    Ath10k::htcWriteLE32(o.data + 28, (_systemSuspended ? 1u : 0u) | (_dmaQuarantine ? 2u : 0u) | (_power.needsRestart ? 4u : 0u));
    o.data[32] = _connection.ssidLength;
    bcopy(_connection.ssid, o.data + 33, _connection.ssidLength);
    strlcpy(reinterpret_cast<char *>(o.data + 68), "1.0.16", 16);
    const auto &r = _connection.radio;
    Ath10k::htcWriteLE32(o.data + 84, (r.requestedPS ? 1u : 0u) | (r.appliedPS ? 2u : 0u) | (r.step ? 4u : 0u));
    Ath10k::htcWriteLE32(o.data + 88, _connection.beaconMisses);
    Ath10k::htcWriteLE32(o.data + 92, _connection.txPowerHalfDbm);
    Ath10k::htcWriteLE32(o.data + 96, _connection.powerConstraintDb);
    Ath10k::htcWriteLE32(o.data + 100, r.completed);
    Ath10k::htcWriteLE32(o.data + 104, _connection.beaconTimeoutMs);
    Ath10k::htcWriteLE32(o.data + 108, (_wmiScan.completed ? 1u : 0u) | (_wmiScan.failed ? 2u : 0u) | (_wmiScan.cancelRequested ? 4u : 0u) | (_wmiScan.started ? 8u : 0u));
    const UInt64 deliveredRx = _connection.rxBytes;
    Ath10k::htcWriteLE32(o.data + 112, static_cast<UInt32>(deliveredRx));
    Ath10k::htcWriteLE32(o.data + 116, static_cast<UInt32>(deliveredRx >> 32));
    o.length = 120;
}
IOReturn Ath10kPCIDevice::controlRequest(IOUserClient *client, const AthControl::Request *r, AthControl::Response *o)
{
    // The network WorkLoop is the same gate used by WMI, but its owner
    // reference lives until free(), not stop(). Keep this device retained
    // across both gated actions and the out-of-gate termination call.
    retain();
    auto *loop = getWorkLoop();
    if (!loop || isInactive()) {
        ATH10K_LOG_WARN("app", "request-not-ready operation=%u workloop=%u inactive=%u",
                        r->operation, loop != nullptr, isInactive());
        release();
        return kIOReturnNotReady;
    }
    IOReturn result = loop->runAction(controlAction, this, client, const_cast<AthControl::Request *>(r), o);
    // NotReady 是 App 轮询时的正常空结果，只有真正的异常返回才记录。
    if (result != kIOReturnSuccess && result != kIOReturnNotReady)
        ATH10K_LOG_WARN_RL("app", 64, "request-action-failed operation=%u result=0x%x",
                           r->operation, static_cast<unsigned>(result));
    if (result == kIOReturnSuccess && r->operation == AthControl::Restart) {
        if (!terminate(kIOServiceRequired)) {
            // The retained network loop is still valid even if stop released the
            // WMI reference. Never roll back the flag from outside the gate.
            const IOReturn recovery = loop->runAction(controlRestartFailed, this);
            ATH10K_LOG_WARN("app", "restart-terminate-failed rollback=0x%x", static_cast<unsigned>(recovery));
            (void)recovery;
            result = kIOReturnNotReady;
        }
    }
    release();
    return result;
}
void Ath10kPCIDevice::closeControl(IOUserClient *client)
{
    if (!client)
        return;

    // Keep the exclusive reservation until the WorkLoop has removed this
    // client's connection ownership and scheduled disconnect. Releasing the
    // port first lets a replacement client open in the gap and then collide
    // with the stale _controlOwner in Connect/Scan/RadioOptions.
    if (_wmiWorkLoop) {
        const IOReturn result = _wmiWorkLoop->runAction(controlAction, this, client, nullptr, nullptr);
        if (result != kIOReturnSuccess)
            ATH10K_LOG_WARN("app", "control-close-cleanup-failed result=0x%x", static_cast<unsigned>(result));
    }

    // If the WorkLoop is already gone, the service is in teardown and cannot
    // accept another client. Otherwise this is deliberately the final step.
    releaseControlPort(client);
}
IOReturn Ath10kPCIDevice::controlAction(OSObject *owner, void *who, void *input, void *output, void *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self)
        return kIOReturnBadArgument;
    auto &s = self->_connection;
    using namespace AthControl;
    if (!input) {
        if (self->_controlOwner == who) {
            self->_controlOwner = nullptr;
            if (!self->_wmiScan.completed)
                self->_wmiScan.cancelRequested = true;
            uint64_t t = 0, n = 0;
            clock_get_uptime(&t);
            absolutetime_to_nanoseconds(t, &n);
            if (Ath10k::requestDisconnect(s, n / 1000000u)) {
                s.diagnostics.cancelOrigin = s.diagnostics.lastCancelOrigin = "client-close";
                self->networkLink(false);
                self->publishConnection();
            } else if (self->_wmiLive.active && s.stage != Ath10k::LinkStage::Disabled) {
                s.diagnostics.cancelOrigin = "client-close";
                s.cancelRequested = true;
                s.portAuthorized = false;
                self->networkLink(false);
                self->publishConnection();
            }
        }
        return kIOReturnSuccess;
    }
    if (self->isInactive() || self->_pmStopping || !self->_wmiWorkLoop)
        return kIOReturnNotReady;
    const auto &r = *static_cast<const Request *>(input);
    auto &o = *static_cast<Response *>(output);
    auto reject = [&](IOReturn code, const char *reason) -> IOReturn {
        (void)reason;
        ATH10K_LOG_WARN_RL("app", 16, "reject op=%u code=0x%x reason=%s stage=%u phase=%u",
                           r.operation, static_cast<unsigned>(code), reason, static_cast<UInt32>(s.stage), s.securityPhase);
        return code;
    };
    if (!validRequestShape(r))
        return reject(kIOReturnBadArgument, "request-invalid");
    bzero(&o, sizeof(o));
    o.version = version;
    o.stage = static_cast<UInt32>(s.stage);
    o.phase = s.securityPhase;
    o.flags = 128 | 512 | 2048 | (self->networkEnabled() ? 1024 : 0) | ((self->_wmiScan.attempted && !self->_wmiScan.completed) ? 256 : 0) | (s.disconnect != Ath10k::DisconnectStage::None ? 64 : 0) | (self->_wmiLive.active ? 1 : 0) | (self->_wmiScan.completed ? 2 : 0) | (self->networkLinkUp() ? 4 : 0) | (s.txOwned ? 8 : 0) | (s.secure ? 16 : 0) | (s.eapolTxFailed ? 32 : 0);
    o.count = self->_wmiBSS.count;
    bcopy(s.local, o.local, 6);
    bcopy(s.bssid, o.bssid, 6);
    if (s.stage == Ath10k::LinkStage::Disabled)
        bcopy(self->_wmiInit.mac, o.local, 6);
    strlcpy(o.error, s.error, sizeof(o.error));
    if (r.operation == Status) {
        // ABI 1 Apps already wait on NotReady during boot and wake. Do not
        // advertise a prepared worker as either active or a failed adapter.
        if (self->_wmiLive.prepared && !self->_wmiLive.active)
            return kIOReturnNotReady;
        return kIOReturnSuccess;
    }
    if (r.operation == BSS) {
        if (r.index >= self->_wmiBSS.count)
            return reject(kIOReturnNotFound, "bss-index");
        const auto &b = self->_wmiBSS.entries[r.index];
        o.data[0] = b.ssidLength;
        o.data[1] = b.privacy;
        bcopy(b.bssid, o.data + 2, 6);
        bcopy(b.ssid, o.data + 8, b.ssidLength);
        o.data[40] = b.advertisedChannel ? b.advertisedChannel : static_cast<UInt8>(b.rxChannel);
        o.data[41] = AthSecurity::supportsWPA2(b.rsn, b.rsnLength);
        Ath10k::htcWriteLE16(o.data + 42, b.rsnLength);
        bcopy(b.rsn, o.data + 44, b.rsnLength);
        o.length = 44 + b.rsnLength;
        Ath10k::htcWriteLE32(o.data + o.length, b.snr);
        o.length += 4;
        Ath10k::htcWriteLE32(o.data + o.length, b.hidden ? 2u : 0u);
        o.length += 4;
        return kIOReturnSuccess;
    }
    if (r.operation == Info) {
        self->fillControlInfo(o);
        return kIOReturnSuccess;
    }
    if (r.operation == Restart) {
        if (self->_controlOwner && self->_controlOwner != who)
            return reject(kIOReturnNotPermitted, "restart-owner");
        return self->requestDeviceRestart() ? kIOReturnSuccess : kIOReturnNotReady;
    }
    if (self->powerIOBlocked())
        return reject(kIOReturnNotReady, "power-blocked");
    if (!self->_wmiLive.active)
        return reject(kIOReturnNotReady, "runtime-inactive");
    if (r.operation == WiFiEnabled) {
        if (self->_controlOwner && self->_controlOwner != who)
            return reject(kIOReturnNotPermitted, "wifi-owner");
        if (r.index > 1 || r.length)
            return reject(kIOReturnBadArgument, "wifi-argument");
        self->setNetworkEnabled(r.index != 0, true);
        o.flags = (o.flags & ~(1024u | 4u)) | (self->networkEnabled() ? 1024u : 0u) | (self->networkLinkUp() ? 4u : 0u);
        return kIOReturnSuccess;
    }
    if (s.disconnect != Ath10k::DisconnectStage::None)
        return reject(kIOReturnBusy, "disconnect-active");
    if (r.operation == RadioOptions) {
        if (self->_controlOwner && self->_controlOwner != who)
            return reject(kIOReturnNotPermitted, "radio-owner");
        if (r.index > 1 || r.length)
            return reject(kIOReturnBadArgument, "radio-argument");
        s.radio.requestedPS = r.index != 0;
        return kIOReturnSuccess;
    }
    if (r.operation == Scan) {
        if (self->_controlOwner && self->_controlOwner != who)
            return reject(kIOReturnNotPermitted, "scan-owner");
        if (r.index > 2)
            return reject(kIOReturnBadArgument, "scan-argument");
        if (r.index == 1) {
            if (!self->_wmiScan.completed)
                self->_wmiScan.cancelRequested = true;
            return kIOReturnSuccess;
        }
        const auto scanAdmission = Ath10kWireless::StationEnginePolicy::scanAdmission(
            self->networkEnabled(),
            r.index != 2 || (s.stage == Ath10k::LinkStage::Connected && s.portAuthorized && s.operatingChannel),
            self->_wmiEvents.rfKill,
            s.stats.step || s.maintenance.step || s.radio.step ||
                s.csa.phase != Ath10k::ChannelSwitchPhase::Idle || !self->_wmiScan.completed ||
                s.wmiOwned || s.txOwned || self->_wmi.credits.outstanding ||
                (s.stage != Ath10k::LinkStage::Disabled &&
                 (s.stage != Ath10k::LinkStage::Connected || !s.portAuthorized)));
        if (scanAdmission == Ath10kWireless::ScanAdmission::NetworkDisabled)
            return reject(kIOReturnNotReady, "scan-network-disabled");
        if (scanAdmission == Ath10kWireless::ScanAdmission::QuickScanUnavailable)
            return reject(kIOReturnNotReady, "scan-quick-not-connected");
        if (scanAdmission == Ath10kWireless::ScanAdmission::RadioBlocked)
            return reject(kIOReturnNotReady, "rfkill");
        if (scanAdmission == Ath10kWireless::ScanAdmission::Busy)
            return reject(kIOReturnBusy, "scan-busy");
        // An explicit caller may supply a scan restriction; an absent/unknown
        // code keeps the configured regulatory policy. The companion app leaves
        // this unset instead of treating the macOS locale as the user's location.
        char requestedCountry[3] {};
        bool requestedCountryValid = false;
        if (r.length >= 2 && r.data[0] && r.data[1]) {
            requestedCountry[0] = static_cast<char>(r.data[0]);
            requestedCountry[1] = static_cast<char>(r.data[1]);
            if (requestedCountry[0] >= 'a' && requestedCountry[0] <= 'z')
                requestedCountry[0] = static_cast<char>(requestedCountry[0] - ('a' - 'A'));
            if (requestedCountry[1] >= 'a' && requestedCountry[1] <= 'z')
                requestedCountry[1] = static_cast<char>(requestedCountry[1] - ('a' - 'A'));
            requestedCountryValid = Ath10k::regulatoryCountry(requestedCountry) != nullptr;
        }
        // Do not build default cache/state temporaries on the kernel stack.
        // The reported double-fault frame matches the 28496-byte cache plus
        // call overhead. A shared prologue can reserve that temporary even for
        // read-only Status/Info calls that never execute the Scan branch.
        const UInt32 generation = self->_wmiScan.generation + 1;
        Ath10k::WMIBSS connectedBSS {};
        bool keepConnected = false;
        if (s.stage == Ath10k::LinkStage::Connected && s.portAuthorized) {
            UInt8 bssidNonzero = 0;
            for (UInt32 i = 0; i < 6; ++i)
                bssidNonzero |= s.bssid[i];
            if (bssidNonzero)
                for (UInt32 i = 0; i < self->_wmiBSS.count; ++i)
                    if (Ath10k::sameMAC(self->_wmiBSS.entries[i].bssid, s.bssid)) {
                        connectedBSS = self->_wmiBSS.entries[i];
                        keepConnected = true;
                        break;
                    }
        }
        Ath10k::resetInPlace(self->_wmiScan);
        self->_wmiScan.generation = generation;
        self->_wmiScan.connectedQuick = r.index == 2;
        self->_wmiScan.connectedBand = 0; // quick scan covers both 2.4 GHz and 5 GHz.
        if (requestedCountryValid) {
            self->_wmiScan.scanCountry[0] = requestedCountry[0];
            self->_wmiScan.scanCountry[1] = requestedCountry[1];
            self->_wmiScan.scanCountryValid = true;
        }
        self->_wmiScan.id = 0xa000 | ((0x36 + generation) & 0xfff);
        // The live cache keeps the previous scan's list visible while the sweep
        // runs; heard beacons merge into it as they arrive. The pending list
        // accumulates this sweep's results and replaces the live cache at
        // completion, so a cancelled scan never wrecks the known BSS world.
        Ath10k::resetInPlace(self->_wmiScanPending);
        if (keepConnected) {
            self->_wmiScanPending.entries[0] = connectedBSS;
            self->_wmiScanPending.count = 1;
        }
        return kIOReturnSuccess;
    }
    if (r.operation == Connect) {
        const auto admission = Ath10kWireless::StationEnginePolicy::connectAdmission(
            self->_wmiEvents.rfKill,
            self->_controlOwner != nullptr,
            s.stage == Ath10k::LinkStage::Disabled,
            self->_wmiScan.failed,
            self->networkEnabled(),
            self->_wmiScan.completed,
            self->_wmiScan.cancelRequested);
        if (admission == Ath10kWireless::ConnectAdmission::RadioBlocked)
            return reject(kIOReturnNotReady, "connect-rfkill");
        if (admission == Ath10kWireless::ConnectAdmission::SessionBusy)
            return reject(kIOReturnExclusiveAccess, "connect-exclusive");
        if (admission == Ath10kWireless::ConnectAdmission::ScanFailed ||
            admission == Ath10kWireless::ConnectAdmission::NetworkDisabled)
            return reject(kIOReturnNotReady, "connect-scan-not-ready");
        if (admission == Ath10kWireless::ConnectAdmission::ScanPending) {
            // Priority preemption: the connect request interrupts an in-flight
            // sweep immediately. The cancelled sweep discards the pending list and
            // keeps the live cache, so the re-issued Connect validates the
            // target against the merged cache once the hardware is free. The app's
            // busy-retry loop re-issues Connect; the stop-scan round trip (a few
            // hundred ms) is the firmware-level minimum, not a full re-scan wait.
            if (!self->_wmiScan.completed)
                self->_wmiScan.cancelRequested = true;
            return reject(kIOReturnBusy, "connect-scan-preempted");
        }
        if (!Ath10kWireless::StationEnginePolicy::validConnectRequest(
                r.index, r.length, r.data))
            return reject(kIOReturnBadArgument, "connect-argument");
        Ath10k::BSSSelection candidate {};
        Ath10k::initBSSSelection(candidate, s);
        candidate.regulatory = self->_regulatory;
        candidate.hiddenSSID = r.index == 1;
        candidate.secure = r.data[1];
        candidate.ssidLength = r.data[0];
        bcopy(r.data + 2, candidate.bssid, 6);
        bzero(candidate.ssid, sizeof(candidate.ssid));
        bcopy(r.data + 8, candidate.ssid, candidate.ssidLength);
        candidate.firmwareHT = self->_wmi.htCapability;
        candidate.firmwareVHT = self->_wmi.vhtCapability;
        candidate.rfChains = static_cast<UInt8>(self->_wmiInit.requestedChainMask == 1 ? 1 : 2);
        const auto selection = Ath10kWireless::BSSSelectionTransaction::validateAndCommitResult(
            candidate,
            [self](Ath10k::BSSSelection &staged) {
                return Ath10k::validateBSSSelection(staged, self->_wmiBSS);
            },
            [&s](const Ath10k::BSSSelection &staged) {
                Ath10k::commitBSSSelection(s, staged);
            });
        if (!selection.succeeded()) {
            const char *error = selection.legacyReason;
            ATH10K_LOG_ERROR("app", "connect-rejected reason=%s bss-count=%u security=%u channel=%u",
                             error, self->_wmiBSS.count, candidate.secure, candidate.operatingChannel);
            s.error = error;
            return kIOReturnUnsupported;
        }
        // A new association starts a new EAPOL-Key sequence: reset the replay
        // baseline and the M3/M4 binding so an earlier handshake can never
        // authorize this one.
        s.eapolDeliveredM3Replay = s.eapolM3Replay = s.eapolTxReplay = 0;
        s.eapolTxKeyInfo = 0;
        s.eapolDeliveredM3 = s.eapolM3Verified = false;
        s.eapolTypeDrops = 0;
        bcopy(self->_wmiInit.mac, s.local, 6);
        self->_controlOwner = static_cast<IOUserClient *>(who);
        s.error = "none";
        s.stage = Ath10k::LinkStage::Scan;
        self->publishConnection();
        return kIOReturnSuccess;
    }
    if (self->_controlOwner != who)
        return reject(kIOReturnNotPermitted, "control-owner");
    if (r.operation == SecurityHold) {
        if (r.index > 1)
            return reject(kIOReturnBadArgument, "security-hold-argument");
        s.eapolPause = r.index != 0;
        if (!s.eapolPause)
            s.txWakePending = true;
        return kIOReturnSuccess;
    }
    if (r.operation == Cancel) {
        if (!self->_wmiScan.completed)
            self->_wmiScan.cancelRequested = true;
        s.diagnostics.cancelOrigin = "app-cancel";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] app-cancel stage=%u security=%u peers=%u first-error=%s\n", static_cast<UInt32>(s.stage), s.securityPhase, s.peerCount, s.error);
        s.cancelRequested = true;
        s.portAuthorized = false;
        self->networkLink(false);
        self->publishConnection();
        return kIOReturnSuccess;
    }
    if (r.operation == Disconnect) {
        uint64_t t = 0, n = 0;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &n);
        if (!Ath10k::requestDisconnect(s, n / 1000000u))
            return reject(kIOReturnBusy, "disconnect-not-ready");
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: [connection] app-disconnect stage=%u security=%u peers=%u first-error=%s\n", static_cast<UInt32>(s.stage), s.securityPhase, s.peerCount, s.error);
        if (!self->_wmiScan.completed)
            self->_wmiScan.cancelRequested = true;
        self->networkLink(false);
        self->publishConnection();
        return kIOReturnSuccess;
    }
    if (r.operation == Abort) {
        self->endWMIRuntime("app-disconnected-reload-required");
        return kIOReturnSuccess;
    }
    if (!Ath10kWireless::StationEnginePolicy::securityOperationAllowed(
            self->networkEnabled(), s.cancelRequested, s.secure,
            s.stage == Ath10k::LinkStage::Connected)) {
        if (!self->networkEnabled() || s.cancelRequested)
            return reject(kIOReturnNotReady, "security-network-disabled");
        return reject(kIOReturnNotReady, "secure-link-required");
    }
    if (r.operation == ReceiveEAPOL) {
        // A delivery token is valid only until the next receive poll or its
        // immediate key-commit operation. An empty poll also expires it, so an
        // ignored/bad-MIC M3 cannot remain eligible for a later InstallKeys.
        s.eapolDeliveredM3 = false;
        s.eapolDeliveredM3Replay = 0;
        if (!s.eapolCount)
            return kIOReturnNotReady;
        o.length = s.eapolLength[s.eapolRead];
        bcopy(s.eapolFrames[s.eapolRead], o.data, o.length);
        // This is only a delivery token, not an authentication decision. It is
        // consumed by InstallKeys/RekeyPair after the trusted Supplicant has
        // successfully verified the MIC for this exact delivered M3.
        UInt16 keyInfo = 0;
        UInt64 replay = 0;
        if (Ath10k::eapolKeyHeader(o.data, o.length, keyInfo, replay) && keyInfo == 0x13ca) {
            s.eapolDeliveredM3 = true;
            s.eapolDeliveredM3Replay = replay;
        }
        AthSecurity::wipe(s.eapolFrames[s.eapolRead], 512);
        s.eapolRead = (s.eapolRead + 1) % 4;
        --s.eapolCount;
        return kIOReturnSuccess;
    }
    if (r.operation == SendEAPOL) {
        // Do not acknowledge the new key before its firmware ACK/ECHO barrier.
        if (s.rekeyKind || (s.securityPhase && s.securityPhase != 3 && s.securityPhase != 5))
            return reject(kIOReturnNotReady, "eapol-state");
        if (s.maintenance.step || s.radio.blocked || s.radio.powerBlocked || s.radio.appliedPS || s.csa.blocked || s.txOwned || s.dataPending || s.txPauseMask)
            return reject(kIOReturnBusy, "eapol-busy");
        if (r.length < 18 || r.data[12] != 0x88 || r.data[13] != 0x8e || !Ath10k::sameMAC(r.data, s.bssid) || !Ath10k::sameMAC(r.data + 6, s.local) || AthSecurity::be16(r.data + 16) != r.length - 18)
            return reject(kIOReturnBadArgument, "eapol-argument");
        // STA 只发送不带 Ack 的 EAPOL-Key（M2/M4/组密钥确认）。Ack 是 AP 侧
        // 的语义，转发 AP 报文等于伪造握手方向，直接拒绝。
        UInt16 keyInfo = 0;
        UInt64 replay = 0;
        if (!Ath10k::eapolKeyHeader(r.data, r.length, keyInfo, replay) || (keyInfo & 0x0080))
            return reject(kIOReturnBadArgument, "eapol-key-header");
        uint64_t now = 0, ns = 0;
        clock_get_uptime(&now);
        absolutetime_to_nanoseconds(now, &ns);
        s.eapolTxFailed = false;
        const char *e = self->submitNetworkPacket(r.data, r.length, false, ns / 1000000u);
        if (e) {
            self->endWMIRuntime(e);
            return kIOReturnError;
        }
        s.eapolTxKeyInfo = keyInfo;
        s.eapolTxReplay = replay;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: [connection] eapol-tx-submit id=%u type=%u key-info=0x%04x bytes=%u security=%u\n", s.txId, r.data[15], keyInfo, r.length, s.securityPhase);
        return kIOReturnSuccess;
    }
    if (r.operation == RekeyGroup || r.operation == RekeyPair) {
        if (s.stats.step || s.maintenance.step || s.radio.step || s.csa.phase != Ath10k::ChannelSwitchPhase::Idle || r.length != 56 || r.data[48] != s.groupCipher || r.data[49] < 1 || r.data[49] > 3 || !s.portAuthorized || s.securityPhase != 5 || s.wmiOwned || s.rekeyKind)
            return reject(kIOReturnBusy, "rekey-busy");
        const UInt32 groupKeyLength = s.groupCipher == AthSecurity::cipherTKIP ? 32 : 16;
        if (groupKeyLength == 16)
            for (unsigned i = 16; i < 32; ++i)
                if (r.data[16 + i])
                    return kIOReturnBadArgument;
        const bool pair = r.operation == RekeyPair;
        if (pair && AthSecurity::equal(r.data, s.installedPair, 16))
            return kIOReturnBadArgument;
        bool sameGroup = s.groupInstalled[r.data[49]] && AthSecurity::equal(r.data + 16, s.installedGroups[r.data[49]], groupKeyLength);
        for (unsigned i = 0; i < 4; ++i)
            if (s.groupInstalled[i] && AthSecurity::equal(r.data + 16, s.installedGroups[i], groupKeyLength) && i != r.data[49])
                return kIOReturnBadArgument;
        if (sameGroup && (!pair || r.data[49] != s.groupIndex))
            return kIOReturnBadArgument;
        if (pair && (!s.eapolDeliveredM3 || s.eapolDeliveredM3Replay <= s.eapolM3Replay))
            return reject(kIOReturnNotReady, "pair-rekey-m3-unverified");
        // 只有 RekeyPair 携带新的成对密钥；组重密钥不重装成对密钥，载荷里的
        // TK 字段（ABI 上保留）不得写进 s.temporalKey，否则一旦阶段机调整就会
        // 把全 0 的单播密钥装进固件。
        if (pair)
            bcopy(r.data, s.temporalKey, 16);
        bcopy(r.data + 16, s.groupKey, 32);
        s.groupIndex = r.data[49];
        bcopy(r.data + 50, s.groupRSC, 6);
        if (!self->_wmiScan.completed)
            self->_wmiScan.cancelRequested = true;
        s.rekeyKind = pair ? 2 : 1;
        s.rekeySkipGroup = pair && sameGroup;
        s.securityPhase = pair ? 1 : 2;
        ++s.rxKeyEpoch; // invalidate RX batches/defragmentation captured before rekey
        s.portAuthorized = false;
        s.submitted = false;
        s.authorizeRequested = false;
        s.securityAck = false;
        if (pair) {
            // RekeyPair is issued only after Supplicant MIC-verifies this M3.
            s.eapolM3Replay = s.eapolDeliveredM3Replay;
            s.eapolM3Verified = true;
            s.eapolDeliveredM3 = false;
            s.eapolDeliveredM3Replay = 0;
        }
        uint64_t t = 0, n = 0;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &n);
        s.sinceMs = n / 1000000u;
        return kIOReturnSuccess;
    }
    if (r.operation == InstallKeys) {
        if (r.length != 56 || r.data[48] != s.groupCipher || r.data[49] < 1 || r.data[49] > 3 || s.securityPhase || s.portAuthorized)
            return reject(kIOReturnBadArgument, "install-argument");
        if (!s.eapolDeliveredM3)
            return reject(kIOReturnNotReady, "install-m3-unverified");
        if (s.groupCipher == AthSecurity::cipherCCMP)
            for (unsigned i = 16; i < 32; ++i)
                if (r.data[16 + i])
                    return reject(kIOReturnBadArgument, "install-ccmp-tail");
        bcopy(r.data, s.temporalKey, 16);
        bcopy(r.data + 16, s.groupKey, 32);
        s.groupIndex = r.data[49];
        bcopy(r.data + 50, s.groupRSC, 6);
        UInt64 pn = 0;
        for (unsigned i = 0; i < 6; ++i)
            pn |= UInt64(s.groupRSC[i]) << (8 * i);
        for (auto &v : s.groupPN)
            v = pn;
        s.securityPhase = 1;
        s.submitted = false;
        // InstallKeys is the trusted Supplicant's post-MIC-verification commit.
        // Only now may this M3 replay value be used for the M4 authorization check.
        s.eapolM3Replay = s.eapolDeliveredM3Replay;
        s.eapolM3Verified = true;
        s.eapolDeliveredM3 = false;
        s.eapolDeliveredM3Replay = 0;
        return kIOReturnSuccess;
    }
    if (r.operation == Authorize) {
        if (s.securityPhase != 3 || !s.lastTxEAPOL || s.txOwned || !s.txComplete || s.txStatus || s.eapolTxFailed)
            return reject(kIOReturnNotReady, "authorize-precondition");
        // Authorize requires an M3 that the trusted Supplicant has MIC-verified
        // and committed through InstallKeys, followed by an actual M4 (not M2 or
        // a group-key ACK) carrying the exact same replay counter.
        if (!s.eapolM3Verified || s.eapolTxKeyInfo != 0x030a || s.eapolTxReplay != s.eapolM3Replay)
            return reject(kIOReturnNotReady, "authorize-handshake-binding");
        s.authorizeRequested = true;
        return kIOReturnSuccess;
    }
    return reject(kIOReturnUnsupported, "operation-unsupported");
}
