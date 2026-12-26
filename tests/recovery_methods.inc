bool Ath10kPCIDevice::requestDeviceRestart()
{
    if (isInactive() || _pmStopping || _systemSuspended || _reprobeRequested || !_pci || _dmaQuarantine || (powerIOBlocked() && !powerRestartAllowed()))
        return false;
    // Prepared is not a failed runtime: the deferred worker still owns
    // initialization. Do not terminate it from a wake/status poll.
    if (_wmiLive.prepared && !_wmiLive.active)
        return false;
    if (_wmiLive.active)
        endWMIRuntime("app-restart-requested");
    // A priority sleep notification can block I/O before taking this gate.
    // Do not request termination if it arrived during quiescence.
    if (_dmaQuarantine || (powerIOBlocked() && !powerRestartAllowed()))
        return false;
    _reprobeRequested = true;
    setProperty("Ath10kRestartTerminationFailed", false);
    _pci->setProperty("Ath10kRecoveryPhase", "restart-requested");
    _pci->setProperty("Ath10kRecoveryDetail", "App requested guarded driver termination and PCI rematch");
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
    self->setProperty("Ath10kRestartTerminationFailed", true);
    self->setProperty("Ath10kRestartTerminationFailures", self->_restartTerminationFailures, 32);
    // The old runtime was stopped before terminate(). Keep it stopped; a
    // later Restart can retry termination without another reset. Do not set
    // PowerState::needsRestart: PM teardown interprets it as a sleep handoff
    // with independently verified DMA isolation. Preserve PM/quarantine state.
    if (!self->_systemSuspended && !self->_dmaQuarantine && (!self->powerIOBlocked() || self->powerRestartAllowed())) {
        self->_wmiLive.status = "restart-terminate-failed";
        self->_connection.error = "restart-terminate-failed";
        self->setProperty("Ath10kWMIRuntimeStatus", self->_wmiLive.status);
        self->setProperty("Ath10kConnectionError", self->_connection.error);
        self->_pci->setProperty("Ath10kRecoveryPhase", "restart-terminate-failed");
        self->_pci->setProperty("Ath10kRecoveryDetail", "Runtime stopped; IOService termination refused; guarded retry required");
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
