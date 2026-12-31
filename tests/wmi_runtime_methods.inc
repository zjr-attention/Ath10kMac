bool Ath10kPCIDevice::powerIOBlocked()
{
    // Atomic load with the OSAtomic barrier, including polling-only builds.
    return !OSCompareAndSwap(0, 0, &_powerIOBlock);
}
bool Ath10kPCIDevice::powerRestartAllowed()
{
    return OSCompareAndSwap(2, 2, &_powerIOBlock);
}
void Ath10kPCIDevice::publishPowerState()
{
    setProperty("Ath10kPowerNotificationRegistered", _powerNotifier != nullptr);
    setProperty("Ath10kPowerIOBlocked", powerIOBlocked());
    setProperty("Ath10kPowerSystemSuspended", _systemSuspended);
    setProperty("Ath10kPowerDeviceOn", _power.deviceOn);
    setProperty("Ath10kPowerRootSleeping", _power.rootSleeping);
    setProperty("Ath10kPowerCapabilitySleeping", _power.capabilitySleeping);
    setProperty("Ath10kPowerRestartRequired", _power.needsRestart);
    setProperty("Ath10kPowerDMAIsolated", _power.dmaIsolated);
    setProperty("Ath10kPowerSleepCount", _power.sleeps, 32);
    setProperty("Ath10kPowerWakeCount", _power.wakes, 32);
    setProperty("Ath10kPowerNotificationCount", _power.notifications, 32);
    setProperty("Ath10kPowerDeviceOffEvents", _power.deviceOffEvents, 32);
    setProperty("Ath10kPowerDeviceOnEvents", _power.deviceOnEvents, 32);
    setProperty("Ath10kPowerStatus", _power.status);
    // Keep the wake handoff visible on the PCI provider. That object survives
    // the driver terminate/rematch cycle, unlike this service's properties.
    if (_pci && _power.needsRestart) {
        _pci->setProperty("Ath10kRecoveryPhase", _power.status);
        _pci->setProperty("Ath10kRecoverySleepCount", _power.sleeps, 32);
        _pci->setProperty("Ath10kRecoveryWakeCount", _power.wakes, 32);
        _pci->setProperty("Ath10kRecoveryDeviceOffEvents", _power.deviceOffEvents, 32);
        _pci->setProperty("Ath10kRecoveryDeviceOnEvents", _power.deviceOnEvents, 32);
        _pci->setProperty("Ath10kRecoveryPowerStatus", _power.status);
    }
}
IOReturn Ath10kPCIDevice::requestPowerEvent(Ath10k::PowerEvent event)
{
    if (event == Ath10k::PowerEvent::SystemSleep || event == Ath10k::PowerEvent::CapabilitySleep || event == Ath10k::PowerEvent::DeviceOff) {
        OSCompareAndSwap(0, 1, &_powerIOBlock);
        OSCompareAndSwap(2, 1, &_powerIOBlock);
    }
    // Block new filter/timer/output work before waiting for the hardware gate.
    // The priority root notification does not return until existing work and
    // verified IRQ/reset quiescence finish, while PCI is still powered.
    pmTraceEvent(Ath10k::PMTraceEvent::PowerDispatchEnter, static_cast<UInt32>(event));
    const IOReturn result = _wmiWorkLoop ? _wmiWorkLoop->runAction(controlPowerState, this,
                                                                   reinterpret_cast<void *>(static_cast<uintptr_t>(event)))
                                         : kIOReturnNotReady;
    pmTraceEvent(Ath10k::PMTraceEvent::PowerDispatchReturn, static_cast<UInt32>(result));
    if (result != kIOReturnSuccess) {
        // Latch a failed transition. A later wake must not clear the block
        // and resume the old runtime. Do not touch MMIO outside the gate.
        if (event == Ath10k::PowerEvent::SystemSleep || event == Ath10k::PowerEvent::CapabilitySleep || event == Ath10k::PowerEvent::DeviceOff)
            OSCompareAndSwap(1, 3, &_powerIOBlock);
        setProperty("Ath10kPowerLastEventFailure", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
        if (_pci) {
            _pci->setProperty("Ath10kRecoveryPowerFailureEvent", static_cast<UInt32>(event), 32);
            _pci->setProperty("Ath10kRecoveryPowerFailureResult", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
        }
        ATH10K_LOG_ERROR("power", "event-dispatch-failed event=%u result=0x%x power-block=%u",
                         static_cast<UInt32>(event), static_cast<unsigned>(result), powerIOBlocked());
    }
    return result;
}
IOReturn Ath10kPCIDevice::controlPowerState(OSObject *owner, void *argument, void *, void *, void *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self)
        return kIOReturnBadArgument;
    const auto event = static_cast<Ath10k::PowerEvent>(reinterpret_cast<uintptr_t>(argument));
    if (self->_pmStopping)
        return self->_pmTeardownSafe ? kIOReturnSuccess : kIOReturnError;
    auto &p = self->_power;
    if (event == Ath10k::PowerEvent::SystemSleep) {
        ++p.notifications;
        p.rootSleeping = true;
    } else if (event == Ath10k::PowerEvent::CapabilitySleep) {
        ++p.notifications;
        p.capabilitySleeping = true;
        p.rootSleeping = true;
    } else if (event == Ath10k::PowerEvent::DeviceOff) {
        ++p.deviceOffEvents;
        p.deviceOn = false;
    } else if (event == Ath10k::PowerEvent::DeviceOn) {
        ++p.deviceOnEvents;
        p.deviceOn = true;
    } else if (event == Ath10k::PowerEvent::CapabilityWake || event == Ath10k::PowerEvent::SleepCancelled) {
        ++p.notifications;
        p.capabilitySleeping = false;
        p.rootSleeping = false;
    } else if (event == Ath10k::PowerEvent::SystemWake) {
        ++p.notifications;
        // Do not authorize a restart before an observed CPU-loss transition ends.
        if (!p.capabilitySleeping)
            p.rootSleeping = false;
    } else
        return kIOReturnBadArgument;
    const bool suspended = p.rootSleeping || !p.deviceOn;
    if (suspended) {
        const bool first = !self->_systemSuspended;
        if (first)
            ++p.sleeps;
        self->_systemSuspended = true;
        p.needsRestart = true;
        OSCompareAndSwap(2, 1, &self->_powerIOBlock);
        if (first) {
            self->endWMIRuntime("suspended-awaiting-wake");
            // Reset failure is not proof of DMA isolation. Reuse the
            // existing PCI bus-master disable/readback fallback under gate.
            // A second PM notification may arrive after PCI is powered off.
            p.dmaIsolated = self->stopDMAForRelease(true);
            if (!p.dmaIsolated)
                OSCompareAndSwap(1, 3, &self->_powerIOBlock);
        }
        p.status = !p.dmaIsolated ? "suspended-dma-isolation-failed" : (self->_dmaQuarantine ? "suspended-dma-quarantined" : "suspended-quiesced");
    } else {
        if (self->_systemSuspended)
            ++p.wakes;
        self->_systemSuspended = false;
        // Do not re-arm old CE rings or reuse security state after PCI sleep.
        // The existing app Restart operation performs full stop/rematch/boot.
        // Keep I/O blocked until that new driver instance is ready.
        if (OSCompareAndSwap(3, 3, &self->_powerIOBlock)) {
            p.needsRestart = true;
            self->_dmaQuarantine = true;
            // Both power indications are on; stop any runtime that survived
            // a failed dispatch, without ever authorizing a rematch.
            self->endWMIRuntime("wake-power-transition-failed");
            p.status = "wake-power-transition-failed";
            self->_wmiLive.status = p.status;
        } else if (p.needsRestart) {
            OSCompareAndSwap(1, 2, &self->_powerIOBlock);
            p.status = self->_dmaQuarantine ? "wake-dma-quarantined" : "wake-restart-required";
            self->_wmiLive.status = p.status;
        } else {
            OSCompareAndSwap(1, 0, &self->_powerIOBlock);
            p.status = "active";
        }
    }
    self->publishPowerState();
    self->publishWMIRuntimeProperties();
    ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: POWER event=%u suspended=%s device-on=%s root-sleep=%s restart=%s status=%s\n",
                             static_cast<UInt32>(event), self->_systemSuspended ? "yes" : "no", p.deviceOn ? "yes" : "no",
                             p.rootSleeping ? "yes" : "no", p.needsRestart ? "yes" : "no", p.status);
    return suspended && (!p.dmaIsolated || self->_dmaQuarantine) ? kIOReturnError : kIOReturnSuccess;
}
bool Ath10kPCIDevice::prepareWMIRuntime()
{
    _wmiLive.attempted = true;
    _wmiLive.status = "runtime-prerequisite";
    if (!_runtimeActive || !_wmiInit.completed || !_wmiInit.txConsumed || _wmi.credits.outstanding || !_wmi.rxOwned || !_boot.rxOwned || _dmaQuarantine)
        return false;
    // Deliberately switch to polling: the bootstrap's raw MSI handler does not
    // drain/ack CE causes. No interrupt/DMA work races this single worker.
    _wmiLive.status = "runtime-mask-failed";
    if (!stopRuntimeCEIRQ())
        return false;
    _runtimeActive = true;
    _runtimeCE1Armed = true;
    _runtimeStatus = "wmi-polling";
    // P1-01：把单 Buffer 接收扩展成独立 Buffer 池；无法安全启动时退回
    // 已验证的单 Buffer 路径，只有 ring 所有权不确定才终止运行时。
    if (!armCE1RxPool()) {
        _wmiLive.status = "runtime-ce1-pool-arm-failed";
        ATH10K_LOG_ERROR("wmi", "ce1-pool-arm-failed slot=%u next=%u entries=%u",
                         _runtimeRxSlot, _runtimeRxNext,
                         Ath10k::kCEHostConfig[Ath10k::kBMICENumToHost].dstEntries);
        return false;
    }
    _wmiLive.status = "runtime-worker-allocation";
    _wmiWorkLoop = getWorkLoop();
    if (_wmiWorkLoop)
        _wmiWorkLoop->retain();
    if (!_wmiWorkLoop)
        return false;
    _wmiTimer = IOTimerEventSource::timerEventSource(
        kIOTimerEventSourceOptionsPriorityWorkLoop, this, wmiTimerFired);
    if (!_wmiTimer)
        return false;
    if (_wmiWorkLoop->addEventSource(_wmiTimer) != kIOReturnSuccess)
        return false;
    _wmiTimerAdded = true;
    _wmiLive.prepared = true;
    _wmiLive.status = "prepared";
    return true; // start() arms only after probeTarget finishes ownership transfer.
}

IOReturn Ath10kPCIDevice::controlWMIRuntime(OSObject *owner, void *reason,
                                            void *, void *, void *)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self)
        return kIOReturnBadArgument;
    if (reason) {
        if (self->_pmStopping)
            return kIOReturnSuccess;
        if (!self->pmCanQuiesce()) {
            self->quarantineRuntimeWithoutMMIO(static_cast<const char *>(reason));
            return kIOReturnNotReady;
        }
        self->endWMIRuntime(static_cast<const char *>(reason));
        return kIOReturnSuccess;
    }
    if (!self->_wmiLive.prepared || !self->_wmiTimer || self->_dmaQuarantine || self->powerIOBlocked())
        return kIOReturnNotReady;
    if (!self->pmReadyForRuntime())
        return kIOReturnNotReady;
    if (self->_wmiLive.active)
        return kIOReturnSuccess; // Already armed.
    if (self->_wmiTimer->setTimeoutMS(10) != kIOReturnSuccess) {
        self->endWMIRuntime("runtime-timer-failed");
        return kIOReturnError;
    }
    if (!self->prepareRuntimePower()) {
        self->endWMIRuntime("runtime-wake-lock-allocation");
        return kIOReturnError;
    }
    const char *irqError = self->startRuntimeWorkerIRQ();
    if (irqError) {
        self->endWMIRuntime(irqError);
        return kIOReturnError;
    }
    // The work-loop gate prevents bottom halves and control commands
    // from observing a partially armed runtime.
    if (self->powerIOBlocked() || !self->pmReadyForRuntime())
        return kIOReturnNotReady;
    self->_wmiLive.active = true;
    self->_rxSetup.allocationAttempts = 0;
    self->_rxSetup.allocationRetryMs = 0;
    self->_wmiLive.status = self->_runtimeIRQArmed ? (self->_irqMessaged ? "active-msi-worker" : "active-intx-worker") : "active-polling";
    self->publishDiagnosticProperties();
    if (self->_pci) {
        self->_pci->setProperty("Ath10kRecoveryPhase", "ready");
        self->_pci->setProperty("Ath10kRecoveryDetail", "Firmware runtime is active; waiting for app scan/connect");
    }
    ATH10K_LOG_RAW_LIFECYCLE("Ath10kMac: WMI RUNTIME ACTIVE mode=%s\n", self->_wmiLive.status);
    return kIOReturnSuccess;
}

const char *Ath10kPCIDevice::serviceRuntime()
{
    const UInt64 passStartNS = Ath10k::uptimeNS();
    // P1-04：每轮服务有界。三类工作各自有时间片与条目配额，任何一类达到
    // 上限都必须让出，剩余工作由 IRQ/timer handoff 的 1 ms 续调度完成。
    _service.begin(passStartNS);
    uint64_t tick = 0, tickNS = 0;
    clock_get_uptime(&tick);
    absolutetime_to_nanoseconds(tick, &tickNS);
    const UInt64 tickMs = tickNS / 1000000u;
    pmTraceRuntimeSample(tickMs);
    const bool maintenance = tickMs - _wmiLive.lastMaintenanceMs >= 1000;
    const UInt64 started = Ath10k::uptimeNS();
    _ethernetAdapter.setRXBatchEnabled(ATH10K_RX_BATCH);
    const char *error = drainWMIRuntime();
    if (!error) {
        uint64_t now = 0, ns = 0;
        clock_get_uptime(&now);
        absolutetime_to_nanoseconds(now, &ns);
        error = serviceWMIEcho(ns / 1000000u);
        if (!error && _wmiEcho.completed)
            error = serviceRxSetup(ns / 1000000u);
        if (!error && _wmiEcho.completed && _rxSetup.completed)
            error = serviceWMIVdevCreate(ns / 1000000u);
        for (UInt32 i = 0; i < 5 && !error; ++i)
            if (i ? _wmiRadio[i - 1].completed : _wmiVdevCreate.completed)
                error = serviceWMIRadio(ns / 1000000u, i);
        if (!error && _wmiVdevCreate.completed && _wmiRadio[0].completed && _wmiRadio[1].completed && _wmiRadio[4].completed)
            error = serviceWMIScanChannels(ns / 1000000u);
        if (!error && _wmiScanChannels.completed)
            error = serviceWMIScan(ns / 1000000u);
    }
    if (!error) {
        uint64_t t = 0, n = 0;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &n);
        error = serviceConnection(n / 1000000u);
    }
    const UInt64 rxStarted = Ath10k::uptimeNS();
    if (!error && tickMs >= _nextRxDoneRetryMs) {
        error = serviceHTTRx();
        _nextRxDoneRetryMs = _rxSetup.rxDoneConsecutiveWaits ? tickMs + 1 : 0;
    }
    _perf.rx.add(Ath10k::uptimeNS() - rxStarted);
    // RX and reorder delivery can unblock TCP ACK/data transmission. Check
    // completions again before returning rather than waiting for another poll.
    if (!error)
        error = serviceDataTX(Ath10k::uptimeNS() / 1000000u);
    // The full diagnostic sweep synchronizes 1023 mappings. Keep it off
    // sustained traffic; completion/DONE/refill validation still runs per MPDU.
    if (maintenance) {
        if (!_wmiLive.nextHealthLogMs)
            _wmiLive.nextHealthLogMs = tickMs + 30000;
        if (tickMs >= _wmiLive.nextHealthLogMs) {
            _wmiLive.nextHealthLogMs = tickMs + 30000;
            ATH10K_LOG_INFO("health", "stage=%s error=%s sec=%u ch=%u width=%u peers=%u tx=%u rx=%u txerr=%u rxdrop=%u wmi-rx=%u rej=%u credits=%u pending=%u beacon-miss=%u last-cmd=0x%x scan=%s",
                            Ath10k::linkStageName(_connection.stage), _connection.error, _connection.securityPhase,
                            _connection.operatingChannel, _connection.width, _connection.peerCount, _connection.txPackets,
                            _connection.rxPackets, _connection.txErrors, _connection.rxDropped, _wmiLive.rxCount,
                            _wmiLive.rejected, _wmi.credits.outstanding, _connection.dataPending,
                            _connection.beaconMisses, _connection.diagnostics.lastCommand,
                            _wmiScan.completed ? "done" : (_wmiScan.failed ? "failed" : "active"));
        }
        const bool idle = _lastMaintenanceRxPackets == _connection.rxPackets && _lastMaintenanceTxPackets == _connection.txPackets;
        if (!error && idle)
            error = sampleHTTRxPool();
        _lastMaintenanceRxPackets = _connection.rxPackets;
        _lastMaintenanceTxPackets = _connection.txPackets;
    }
    flushNetworkRX();
    _ethernetAdapter.setRXBatchEnabled(false);
    if (_connection.fwStats.observedSerial != _connection.fwStats.serial) {
        _connection.fwStats.observedSerial = _connection.fwStats.serial;
        _connection.fwStats.observedMs = tickMs;
    }
    if (_connection.fwStats.observedNoiseSerial != _connection.fwStats.noiseSerial) {
        _connection.fwStats.observedNoiseSerial = _connection.fwStats.noiseSerial;
        _connection.fwStats.noiseObservedMs = tickMs;
    }
    if (_connection.fwStats.observedRateSerial != _connection.fwStats.rateSerial) {
        _connection.fwStats.observedRateSerial = _connection.fwStats.rateSerial;
        _connection.fwStats.rateObservedMs = tickMs;
    }
    _perf.worker.add(Ath10k::uptimeNS() - started);
    if (maintenance) {
        _wmiLive.lastMaintenanceMs = tickMs;
        publishWMIRuntimeProperties();
    }
    // 关联级错误只结束本次关联：保留运行时，让 App 重新发起连接。
    if (error && Ath10k::associationLevelError(error)) {
        ATH10K_LOG_WARN("conn", "association-aborted reason=%s stage=%u security=%u peers=%u",
                        error, static_cast<UInt32>(_connection.stage), _connection.securityPhase, _connection.peerCount);
        Ath10k::connectionFailure(_connection, error);
        _connection.cancelRequested = true;
        _connection.portAuthorized = false;
        if (networkLinkUp())
            networkLink(false);
        publishConnection();
        error = nullptr;
    }
    // 记录本轮耗时/各类处理量/让出次数/最长饥饿；truncated 保留到下一次
    // begin()，供 IRQ/timer handoff 判断是否安排续调度。
    _service.end(Ath10k::uptimeNS(), tickMs);
    return error;
}

void Ath10kPCIDevice::wmiTimerFired(OSObject *owner, IOTimerEventSource *timer)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, owner);
    if (!self || timer != self->_wmiTimer || !self->_wmiLive.active || self->powerIOBlocked())
        return;
    if (self->_runtimeIRQArmed) {
        if (!self->maskRuntimeWorkerIRQ()) {
            self->endWMIRuntime("runtime-irq-mask");
            return;
        }
        for (UInt32 ce = 1; ce <= 3; ++ce)
            if (!self->_regs.write32(Ath10k::ceBaseAddress(ce) + Ath10k::kCEHostIS, Ath10k::kCEHostInterruptMask)) {
                self->endWMIRuntime("runtime-irq-ack");
                return;
            }
    }
    const char *error = self->serviceRuntime();
    if (error) {
        if (Ath10k::deferRetryableRuntimeState(self->_wmiLive, error, Ath10k::uptimeNS() / 1000000u)) {
            if (timer->setTimeoutMS(1) != kIOReturnSuccess)
                self->endWMIRuntime("runtime-timer-failed");
            return;
        }
        self->endWMIRuntime(error);
        return;
    }
    Ath10k::clearRetryableRuntimeState(self->_wmiLive);
    bool pending = self->_rxSetup.pendingMPDUs != 0 || self->_wmiLive.mmioDeferred ||
                   self->_wmiLive.ce1RepostPending || self->_wmiLive.ce2RepostPending ||
                   self->_service.truncated;
    self->_wmiLive.mmioDeferred = false;
    if (self->_runtimeIRQArmed) {
        UInt32 summary = 0;
        const auto summaryResult = self->_regs.read32Result(
            Ath10k::kQca6174RegisterLayout.ceWrapperBaseAddress, summary);
        if (summaryResult == Ath10kRegisterIO::AccessResult::Deferred) {
            // Preserve the masked state and retry on the next short poll. A
            // transient wake-lock contention is not grounds to reset firmware.
            pending = true;
        } else if (summaryResult != Ath10kRegisterIO::AccessResult::Granted) {
            self->endWMIRuntime(summaryResult == Ath10kRegisterIO::AccessResult::Denied
                                    ? "runtime-irq-summary-denied"
                                    : "runtime-irq-summary-fault");
            return;
        } else {
            pending |= ((summary >> 8) & 0x0e) != 0;
        }
        if (!pending) {
            if (!self->unmaskRuntimeWorkerIRQ()) {
                self->endWMIRuntime("runtime-irq-unmask");
                return;
            }
            // Lost Wakeup 收尾：masked 期间到达的 MSI 没有可重放的边沿。
            // unmask 之后必须重查 cause，只剩这一处一次性重读（不再循环）。
            UInt32 recheck = 0;
            const auto recheckResult = self->_regs.read32Result(
                Ath10k::kQca6174RegisterLayout.ceWrapperBaseAddress, recheck);
            if (recheckResult == Ath10kRegisterIO::AccessResult::Deferred) {
                pending = true;
            } else if (recheckResult != Ath10kRegisterIO::AccessResult::Granted) {
                self->endWMIRuntime(recheckResult == Ath10kRegisterIO::AccessResult::Denied
                                        ? "runtime-irq-summary-denied"
                                        : "runtime-irq-summary-fault");
                return;
            } else {
                pending = ((recheck >> 8) & 0x0e) != 0;
            }
            if (pending)
                ++self->_runtimeIRQReschedules;
        }
        self->_runtimeIRQDeferred = pending;
    }
    bool asleep = false;
    error = self->idleRuntimePower(pending, asleep);
    if (error) {
        self->endWMIRuntime(error);
        return;
    }
    self->_wmiLive.pollIntervalMs = asleep ? 100 : (pending ? 1 : (self->_connection.stage == Ath10k::LinkStage::Connected && !self->_runtimeIRQArmed ? 1 : 10));
    if (timer->setTimeoutMS(self->_wmiLive.pollIntervalMs) != kIOReturnSuccess)
        self->endWMIRuntime("runtime-timer-failed");
}

void Ath10kPCIDevice::endWMIRuntime(const char *reason)
{
    // Called only under the work-loop gate, including stop/PM/shutdown paths.
    if (!_wmiLive.prepared && !_wmiLive.active)
        return;
    g_wmiRuntimeLastStopReason = reason;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: RUNTIME STOP context reason=%s stage=%u security=%u disconnect=%u peers=%u cmd=0x%x wmi-owned=%u credit-pending=%u tx-owned=%u tx-pending=%u tx-watchdog-timeouts=%u tx-retries=%u doorbell-deferred=%u doorbell-unconfirmed=%u first-error=%s\n",
                      reason, static_cast<UInt32>(_connection.stage), _connection.securityPhase, static_cast<UInt32>(_connection.disconnect),
                      _connection.peerCount, _connection.diagnostics.lastCommand, _connection.wmiOwned, _wmi.credits.outstanding, _connection.txOwned,
                      _connection.dataPending, _connection.dataTimeouts, _connection.txTransientRetries, _connection.dataDoorbellDeferred,
                      _connection.dataDoorbellUnconfirmed, _connection.error);
    ATH10K_LOG_ERROR("runtime", "stop reason=%s stage=%u error=%s wmi=%s init=%s rx-setup=%s scan=%s fw-crash=%u credits=%u rx=%u tx=%u rejected=%u quarantine=%u",
                     reason, static_cast<UInt32>(_connection.stage), _connection.error, _wmiLive.status, _wmiInit.status,
                     _rxSetup.status, _wmiScan.status, _boot.firmwareCrash, _wmi.credits.outstanding,
                     _connection.rxPackets, _connection.txPackets, _wmiLive.rejected, _dmaQuarantine);
    stopRuntimeWorkerIRQ();
    const bool wakeOK = finishRuntimePower();
    pauseRXReserve();
    networkLink(false);
    if (_connection.stage != Ath10k::LinkStage::Disabled) {
        _connection.stage = Ath10k::LinkStage::Failed;
        _connection.error = reason;
    }
    _wmiLive.active = false;
    _wmiLive.prepared = false;
    _wmiLive.status = reason;
    Ath10k::clearRetryableRuntimeState(_wmiLive);
    _wmiLive.mmioDeferred = false;
    _wmiLive.ce1RepostPending = _wmiLive.ce2RepostPending = false;
    _wmiLive.ce1RepostRetryable = _wmiLive.ce2RepostRetryable = false;
    _wmiLive.ce1RepostSinceMs = _wmiLive.ce2RepostSinceMs = 0;
    // 池索引随运行时停止失效；Buffer 仍由本对象持有，便于 quarantine 保留映射。
    _ce1RxPool.stop();
    if (_rxSetup.attempted)
        _rxSetup.status = reason;
    if (_wmiVdevCreate.attempted && !_wmiVdevCreate.completed)
        _wmiVdevCreate.status = reason;
    for (auto &radio : _wmiRadio)
        if (radio.attempted && !radio.completed)
            radio.status = reason;
    if (_wmiScanChannels.attempted && !_wmiScanChannels.completed)
        _wmiScanChannels.status = reason;
    if (_wmiScan.attempted && !_wmiScan.completed)
        _wmiScan.status = reason;
    if (_wmiEcho.attempted && !_wmiEcho.completed)
        _wmiEcho.status = reason;
    if (_wmiTimer) {
        _wmiTimer->cancelTimeout();
        _wmiTimer->disable();
    }
    const bool irqOK = stopRuntimeCEIRQ();
    // Reset is still attempted if interrupt masking fails; DMA release also
    // has the independent bus-master-disable verification as a fallback.
    const bool resetOK = quiesceTargetAfterBMI();
    Ath10k::wipeConnectionSecrets(_connection);
    wipeSecurityCommand();
    if (resetOK)
        releaseTargetWake(_runtimeWakeAsserted);
    if (!wakeOK || !irqOK || !resetOK)
        _dmaQuarantine = true;
    _runtimeWakeAsserted = false;
    restorePCIeBringupParity();
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WMI RUNTIME STOP reason=%s polls=%u rx=%u irq-stop=%s reset=%s\n",
                      reason, _wmiLive.polls, _wmiLive.rxCount, irqOK ? "yes" : "no", resetOK ? "yes" : "no");
    publishDiagnosticProperties();
}

void Ath10kPCIDevice::releaseWMIRuntime()
{
    if (_wmiWorkLoop)
        _wmiWorkLoop->runAction(controlWMIRuntime, this, const_cast<char *>("stopped"));
    if (_wmiTimer) {
        _wmiTimer->cancelTimeout();
        _wmiTimer->disable();
        if (_wmiWorkLoop && _wmiTimerAdded)
            _wmiWorkLoop->removeEventSource(_wmiTimer);
        _wmiTimerAdded = false;
        _wmiTimer->release();
        _wmiTimer = nullptr;
    }
    // Disarm under the same lock used by the filter before detaching it.
    stopRuntimeWorkerIRQ();
    if (_runtimeIRQ) {
        if (_runtimeIRQAdded && _wmiWorkLoop)
            _wmiWorkLoop->removeEventSource(_runtimeIRQ);
        _runtimeIRQAdded = false;
        _runtimeIRQ->release();
        _runtimeIRQ = nullptr;
    }
    // The event source has unregistered its provider handler. Its lock must
    // outlive the source, including partial initialization failures.
    if (_runtimeIRQLock) {
        IOSimpleLockFree(_runtimeIRQLock);
        _runtimeIRQLock = nullptr;
    }
    _regs.setAccessHook(nullptr, nullptr, nullptr);
    if (_runtimeWakeLock) {
        IOSimpleLockFree(_runtimeWakeLock);
        _runtimeWakeLock = nullptr;
    }
    if (_wmiWorkLoop) {
        _wmiWorkLoop->release();
        _wmiWorkLoop = nullptr;
    }
}

IOReturn Ath10kPCIDevice::setPowerState(unsigned long state, IOService *device)
{
    pmTraceEvent(Ath10k::PMTraceEvent::SetStateEnter, static_cast<UInt32>(state), device == this);
    setProperty("Ath10kPowerLastDeviceOrdinal", static_cast<UInt64>(state), 64);
    const IOReturn result = (device != this || state > 1) ? kIOReturnBadArgument : requestPowerEvent(state ? Ath10k::PowerEvent::DeviceOn : Ath10k::PowerEvent::DeviceOff);
    setProperty("Ath10kPowerLastDeviceResult", static_cast<UInt64>(static_cast<UInt32>(result)), 64);
    pmTraceEvent(Ath10k::PMTraceEvent::SetStateReturn, static_cast<UInt32>(state), static_cast<UInt32>(result));
    return result == kIOReturnSuccess ? kIOPMAckImplied : static_cast<IOReturn>(Ath10k::kPowerFailureAckTimeoutUS);
}

void Ath10kPCIDevice::systemWillShutdown(IOOptionBits specifier)
{
    if (_wmiWorkLoop)
        _wmiWorkLoop->runAction(controlWMIRuntime, this, const_cast<char *>("system-shutdown"));
    super::systemWillShutdown(specifier);
}

void Ath10kPCIDevice::publishWMIRuntimeProperties()
{
    // Capture all INTx counters under the same lock used by runtimeIRQFilter.
    // The lock is absent only during pre-IRQ startup, before the filter can
    // run. Release it before IORegistry calls: property publication is not part
    // of the interrupt critical section and remains a sequence of independent
    // registry updates (not an atomic multi-property transaction).
    UInt32 intxCauseReadFailureCount = 0;
    UInt32 intxCauseDeferredCount = 0;
    UInt32 intxCauseDeniedCount = 0;
    UInt32 intxCauseFaultCount = 0;
    UInt32 intxCauseAllOnesCount = 0;
    UInt32 intxNotOursCount = 0;
    UInt32 intxOwnedCount = 0;
    UInt32 intxMaskFailureCount = 0;
    if (_runtimeIRQLock) {
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(_runtimeIRQLock);
        intxCauseReadFailureCount = _runtimeIRQIntxCauseReadFailureCount;
        intxCauseDeferredCount = _runtimeIRQIntxCauseDeferredCount;
        intxCauseDeniedCount = _runtimeIRQIntxCauseDeniedCount;
        intxCauseFaultCount = _runtimeIRQIntxCauseFaultCount;
        intxCauseAllOnesCount = _runtimeIRQIntxCauseAllOnesCount;
        intxNotOursCount = _runtimeIRQIntxNotOursCount;
        intxOwnedCount = _runtimeIRQIntxOwnedCount;
        intxMaskFailureCount = _runtimeIRQIntxMaskFailureCount;
        IOSimpleLockUnlockEnableInterrupt(_runtimeIRQLock, state);
    } else {
        // Before IRQ-lock allocation the event source is not armed, so no
        // runtimeIRQFilter writer can race these initialization-time reads.
        intxCauseReadFailureCount = _runtimeIRQIntxCauseReadFailureCount;
        intxCauseDeferredCount = _runtimeIRQIntxCauseDeferredCount;
        intxCauseDeniedCount = _runtimeIRQIntxCauseDeniedCount;
        intxCauseFaultCount = _runtimeIRQIntxCauseFaultCount;
        intxCauseAllOnesCount = _runtimeIRQIntxCauseAllOnesCount;
        intxNotOursCount = _runtimeIRQIntxNotOursCount;
        intxOwnedCount = _runtimeIRQIntxOwnedCount;
        intxMaskFailureCount = _runtimeIRQIntxMaskFailureCount;
    }
    setProperty("Ath10kINTxCauseReadFailureCount", static_cast<UInt64>(intxCauseReadFailureCount), 32);
    setProperty("Ath10kINTxCauseDeferredCount", static_cast<UInt64>(intxCauseDeferredCount), 32);
    setProperty("Ath10kINTxCauseDeniedCount", static_cast<UInt64>(intxCauseDeniedCount), 32);
    setProperty("Ath10kINTxCauseFaultCount", static_cast<UInt64>(intxCauseFaultCount), 32);
    setProperty("Ath10kINTxCauseAllOnesCount", static_cast<UInt64>(intxCauseAllOnesCount), 32);
    setProperty("Ath10kINTxNotOursCount", static_cast<UInt64>(intxNotOursCount), 32);
    setProperty("Ath10kINTxOwnedCount", static_cast<UInt64>(intxOwnedCount), 32);
    setProperty("Ath10kINTxMaskFailureCount", static_cast<UInt64>(intxMaskFailureCount), 32);
    setProperty("Ath10kRuntimeIRQMetadataValid", _runtimeIRQMetadataValid);
    setProperty("Ath10kRuntimeIRQAutoDisable", _runtimeIRQAutoDisable);
    setProperty("Ath10kRuntimeIRQProviderType", (UInt64)(_runtimeIRQProviderType < 0 ? 0xffffffffu : (UInt32)_runtimeIRQProviderType), 32);
    setProperty("Ath10kRuntimeIRQProviderTypeName", _runtimeIRQProviderType == kIOInterruptTypeLevel ? "level" : (_runtimeIRQProviderType == kIOInterruptTypeEdge ? "edge" : ((_runtimeIRQProviderType & kIOInterruptTypePCIMessaged) ? "pci-messaged" : "unknown")));
    Ath10k::RegulatoryPolicy scanPolicy = _regulatory;
    if (_wmiScan.scanCountryValid) {
        const auto *requested = Ath10k::regulatoryCountry(_wmiScan.scanCountry);
        if (requested)
            scanPolicy.scanCountry = requested;
    }
    setProperty("Ath10kWMIUnknownEvents", _wmiEvents.unknownCount, 32);
    setProperty("Ath10kWMILastUnknownEvent", _wmiEvents.unknownId, 32);
    setProperty("Ath10kWMITemperatureEvents", _wmiEvents.temperatureCount, 32);
    setProperty("Ath10kWMITemperatureCelsius", static_cast<UInt32>(_wmiEvents.temperature), 32);
    setProperty("Ath10kWMIRFKill", _wmiEvents.rfKill);
    setProperty("Ath10kWMIPeerKickouts", _wmiEvents.kickoutCount, 32);
    setProperty("Ath10kWMIKeyNotifications", _wmiEvents.keyCompleteCount, 32);
    setProperty("Ath10kFirmwareStatsDecoded", _wmiEvents.statsDecoded, 32);
    setProperty("Ath10kFirmwareStatsUnsupported", _wmiEvents.statsUnsupported, 32);
    setProperty("Ath10kWMIHostMemoryOwned", _wmiInit.hostMemoryOwned);
    setProperty("Ath10kWMIHostMemoryChunks", _wmiInit.hostMemoryCount, 32);
    UInt32 hostBytes = 0;
    for (UInt32 i = 0; i < _wmiInit.hostMemoryCount && i < Ath10k::kWMIHostMemoryMax; ++i)
        hostBytes += _wmiInit.hostMemory[i].bytes;
    setProperty("Ath10kWMIHostMemoryBytes", hostBytes, 32);
    publishRuntimePower();
    publishPowerState();
    publishConnection();
    setProperty("Ath10kWMIVdevCreateAttempted", _wmiVdevCreate.attempted);
    setProperty("Ath10kWMIVdevCreateSubmitted", _wmiVdevCreate.submitted);
    setProperty("Ath10kWMIVdevCreateTxConsumed", _wmiVdevCreate.txConsumed);
    setProperty("Ath10kWMIVdevCreateCreditReturned", _wmiVdevCreate.creditReturned);
    setProperty("Ath10kWMIVdevCreateTransportSucceeded", _wmiVdevCreate.completed);
    setProperty("Ath10kWMIVdevCreateTxDMAOwned", _wmiVdevCreate.txOwned);
    setProperty("Ath10kWMIVdevCreateStatus", _wmiVdevCreate.status);
    setProperty("Ath10kWMIVdevCreateElapsedMs", _wmiVdevCreate.elapsedMs, 64);
    setProperty("Ath10kRxSetupStage", _rxSetup.stage, 32);
    setProperty("Ath10kRxSetupStatus", _rxSetup.status);
    setProperty("Ath10kRxSetupTxIndexReadAttempts", _rxSetup.txIndexReadAttempts, 32);
    setProperty("Ath10kRxSetupTxIndexReadFailures", _rxSetup.txIndexReadFailures, 32);
    setProperty("Ath10kRxSetupTxIndexUnexpectedReads", _rxSetup.txIndexUnexpectedReads, 32);
    setProperty("Ath10kRxSetupTxIndexLastCE", _rxSetup.txIndexLastCE, 32);
    setProperty("Ath10kRxSetupTxIndexLastValue", _rxSetup.txIndexLastValue, 32);
    setProperty("Ath10kRxSetupTxIndexLastReadSucceeded", _rxSetup.txIndexLastReadSucceeded);
    setProperty("Ath10kRxSetupTransportSucceeded", _rxSetup.completed);
    setProperty("Ath10kRxFilterBarrierReplied", _filterEcho.replyReceived);
    setProperty("Ath10kHTTVersionMajor", _rxSetup.major, 32);
    setProperty("Ath10kHTTVersionMinor", _rxSetup.minor, 32);
    setProperty("Ath10kHTTMessages", _rxSetup.messages, 32);
    setProperty("Ath10kHTTLastType", _rxSetup.lastType, 32);
    setProperty("Ath10kHTTRxPoolDone", _rxSetup.rxDone, 32);
    setProperty("Ath10kHTTRxPoolPosted", Ath10k::kHTTRxPosted, 32);
    setProperty("Ath10kHTTRxRingDMAOwned", _rxSetup.ringOwned);
    UInt32 httRxChunksAllocated = 0;
    for (const auto &chunk : _httRxPool)
        if (chunk.allocated())
            ++httRxChunksAllocated;
    setProperty("Ath10kHTTRxPoolChunks", Ath10k::kHTTRxChunks, 32);
    setProperty("Ath10kHTTRxPoolChunkBytes", Ath10k::kHTTRxChunkBytes, 32);
    setProperty("Ath10kHTTRxPoolChunksAllocated", httRxChunksAllocated, 32);
    setProperty("Ath10kHTTRxAllocationAttempts", _rxSetup.allocationAttempts, 32);
    setProperty("Ath10kHTTRxAllocationBuffer", _rxSetup.allocationBuffer);
    setProperty("Ath10kHTTRxAllocationChunk", _rxSetup.allocationChunk, 32);
    setProperty("Ath10kHTTRxAllocationFailure", _rxSetup.allocationFailure);
    setProperty("Ath10kHTTRxAllocationStatus", _rxSetup.allocationStatus, 32);
    setProperty("Ath10kHTTRxAllocationBytes", _rxSetup.allocationBytes, 64);
    setProperty("Ath10kHTTRxAllocationPhysical", _rxSetup.allocationPhysical, 64);
    setProperty("Ath10kRegulatoryCountry", _regulatory.country ? _regulatory.country->alpha2 : "invalid");
    setProperty("Ath10kRegulatoryStatus", _regulatory.status);
    setProperty("Ath10kRegulatoryIndoor", _regulatory.indoor);
    setProperty("Ath10kRegulatoryEEPROM", (UInt64)_regulatory.eepromRD, 32);
    setProperty("Ath10kRegulatoryDomain", (UInt64)_regulatory.domain, 32);
    setProperty("Ath10kRegulatoryTxCeilingHalfDbm", (UInt64)_regulatory.ceilingHalfDbm, 32);
    setProperty("Ath10kRegulatoryCapsPresent", _wmi.regCapsPresent);
    setProperty("Ath10kRegulatoryCapsTLVBytes", UInt64(_wmi.regCapsBytes), 32);
    setProperty("Ath10kRegulatoryCapsTLVOffset", UInt64(_wmi.regCapsOffset), 32);
    setProperty("Ath10kRegulatoryCapsTLVCount", UInt64(_wmi.regCapsCount), 32);
    setProperty("Ath10kRegulatoryFirmwareLow2", UInt64(_wmi.low2), 32);
    setProperty("Ath10kRegulatoryFirmwareHigh2", UInt64(_wmi.high2), 32);
    setProperty("Ath10kRegulatoryFirmwareLow5", UInt64(_wmi.low5), 32);
    setProperty("Ath10kRegulatoryFirmwareHigh5", UInt64(_wmi.high5), 32);
    setProperty("Ath10kRegulatoryFirmwareMinPowerRaw", UInt64(_wmi.hwMinPower), 32);
    setProperty("Ath10kRegulatoryFirmwareMaxPowerRaw", UInt64(_wmi.hwMaxPower), 32);
    setProperty("Ath10kRegulatoryCommandComplete", _wmiRadio[2].completed);
    setProperty("Ath10kPower2GCommandComplete", _wmiRadio[3].completed);
    setProperty("Ath10kPower5GCommandComplete", _wmiRadio[4].completed);
    setProperty("Ath10kRegulatoryScanCount", (UInt64)Ath10k::regulatoryScanCount(&scanPolicy), 32);
    setProperty("Ath10kWMIRadioTXStatus", _wmiRadio[0].status);
    setProperty("Ath10kWMIRadioRXStatus", _wmiRadio[1].status);
    setProperty("Ath10kWMIRadioTransportSucceeded", _wmiRadio[0].completed && _wmiRadio[1].completed);
    setProperty("Ath10kWMIRuntimeRawCount", _wmiLive.rawCount, 32);
    setProperty("Ath10kWMIRuntimeRawCE1", _wmiLive.rawCE1, 32);
    setProperty("Ath10kWMIRuntimeRawCE2", _wmiLive.rawCE2, 32);
    setProperty("Ath10kWMIRuntimeLastEndpointCE1", _wmiLive.lastEndpointCE1, 8);
    setProperty("Ath10kWMIRuntimeLastEndpointCE2", _wmiLive.lastEndpointCE2, 8);
    setProperty("Ath10kWMIRuntimeLastPayloadByteCE1", _wmiLive.lastPayloadByteCE1, 8);
    setProperty("Ath10kWMIRuntimeLastPayloadByteCE2", _wmiLive.lastPayloadByteCE2, 8);
    setProperty("Ath10kHTTRuntimeLastType", _wmiLive.lastHTTType, 8);
    setProperty("Ath10kHTTRuntimeFrames", _wmiLive.httFrames, 32);
    setProperty("Ath10kHTTRuntimeRejected", _wmiLive.httRejected, 32);
    setProperty("Ath10kHTTRuntimeFramesCE1", _wmiLive.httFramesCE1, 32);
    setProperty("Ath10kHTTRuntimeFramesCE2", _wmiLive.httFramesCE2, 32);
    setProperty("Ath10kHTTRuntimeRejectedCE1", _wmiLive.httRejectedCE1, 32);
    setProperty("Ath10kHTTRuntimeRejectedCE2", _wmiLive.httRejectedCE2, 32);
    setProperty("Ath10kHTTRuntimeLastCE", _wmiLive.lastHTTCE, 8);
    setProperty("Ath10kHTTRuntimeLastEndpoint", _wmiLive.lastHTTEndpoint, 8);
    setProperty("Ath10kHTTRuntimeLastBytes", _wmiLive.lastHTTBytes, 32);
    setProperty("Ath10kHTTRuntimeLastPayloadBytes", _wmiLive.lastHTTPayloadBytes, 32);
    setProperty("Ath10kHTTRuntimeLastReject", _wmiLive.lastHTTReject);
    setProperty("Ath10kWMIRuntimeRawMgmt", _wmiLive.rawMgmt, 32);
    setProperty("Ath10kWMIRuntimeRejected", _wmiLive.rejected, 32);
    setProperty("Ath10kWMIScanChannelsAttempted", _wmiScanChannels.attempted);
    setProperty("Ath10kWMIScanChannelsSubmitted", _wmiScanChannels.submitted);
    setProperty("Ath10kWMIScanChannelsTxConsumed", _wmiScanChannels.txConsumed);
    setProperty("Ath10kWMIScanChannelsCreditReturned", _wmiScanChannels.creditReturned);
    setProperty("Ath10kWMIScanChannelsTransportSucceeded", _wmiScanChannels.completed);
    setProperty("Ath10kWMIScanChannelsTxDMAOwned", _wmiScanChannels.txOwned);
    setProperty("Ath10kWMIScanChannelsStatus", _wmiScanChannels.status);
    setProperty("Ath10kWMIScanChannelsElapsedMs", _wmiScanChannels.elapsedMs, 64);
    setProperty("Ath10kWMIScanAttempted", _wmiScan.attempted);
    setProperty("Ath10kWMIScanSubmitted", _wmiScan.submitted);
    setProperty("Ath10kWMIScanTxConsumed", _wmiScan.txConsumed);
    setProperty("Ath10kWMIScanCreditReturned", _wmiScan.creditReturned);
    setProperty("Ath10kWMIScanSucceeded", _wmiScan.completed && !_wmiScan.failed && !_wmiScan.cancelRequested);
    setProperty("Ath10kWMIScanTxDMAOwned", _wmiScan.txOwned);
    setProperty("Ath10kWMIScanGeneration", _wmiScan.generation, 32);
    setProperty("Ath10kWMIScanID", _wmiScan.id, 32);
    setProperty("Ath10kWMIScanCancelRequested", _wmiScan.cancelRequested);
    setProperty("Ath10kWMIScanStopSubmitted", _wmiScan.stopSubmitted);
    setProperty("Ath10kWMIScanStopConsumed", _wmiScan.stopConsumed);
    setProperty("Ath10kWMIScanStopCreditReturned", _wmiScan.stopCreditReturned);
    setProperty("Ath10kWMIScanCancelElapsedMs", _wmiScan.cancelElapsedMs, 64);
    setProperty("Ath10kWMIScanStatus", _wmiScan.status);
    setProperty("Ath10kWMIScanElapsedMs", _wmiScan.elapsedMs, 64);
    setProperty("Ath10kWMIScanStarted", _wmiScan.started);
    setProperty("Ath10kWMIScanTerminal", _wmiScan.terminal);
    setProperty("Ath10kWMIScanFailed", _wmiScan.failed);
    setProperty("Ath10kWMIScanEventCount", _wmiScan.eventCount, 32);
    setProperty("Ath10kWMIScanLastEventType", _wmiScan.lastType, 32);
    setProperty("Ath10kWMIScanReason", _wmiScan.reason, 32);
    setProperty("Ath10kWMIScanFrequency", _wmiScan.frequency, 32);
    setProperty("Ath10kWMIScanPlannedChannels", "1,2,3,4,5,6,7,8,9,10,11,12,13,36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165");
    setProperty("Ath10kWMIScanVisitedMask", _wmiScan.visitedMask, 64);
    // Legacy property means every entry in the fixed physical channel table,
    // not every channel planned by this particular regulatory scan.
    setProperty("Ath10kWMIScanAllChannelsObserved", _wmiScan.visitedMask == ((1ULL << Ath10k::kWMIScanChannelCount) - 1));
    const UInt64 observedPlannedMask = _wmiScan.visitedMask & _wmiScan.plannedMask;
    const UInt32 plannedChannelCount = Ath10k::wmiScanMaskCount(_wmiScan.plannedMask);
    const UInt32 visitedPlannedCount = Ath10k::wmiScanMaskCount(observedPlannedMask);
    setProperty("Ath10kWMIScanPlannedMask", _wmiScan.plannedMask, 64);
    setProperty("Ath10kWMIScanObservedPlannedMask", observedPlannedMask, 64);
    setProperty("Ath10kWMIScanPlannedChannelCount", plannedChannelCount, 32);
    setProperty("Ath10kWMIScanVisitedPlannedCount", visitedPlannedCount, 32);
    setProperty("Ath10kWMIScanCoveragePercent", Ath10k::wmiScanCoveragePercent(_wmiScan.plannedMask, _wmiScan.visitedMask), 32);
    setProperty("Ath10kWMIScanCoverageComplete", Ath10k::wmiScanCoverageComplete(_wmiScan.plannedMask, _wmiScan.visitedMask));
    setProperty("Ath10kWMIScanCoverageStatus", Ath10k::wmiScanCoverageStatus(_wmiScan));
    setProperty("Ath10kWMIScanDwellMs", Ath10k::kWMIScanDwellMs, 32);
    setProperty("Ath10kWMIScanFastDwellMs", Ath10k::kWMIScanFastDwellMs, 32);
    setProperty("Ath10kWMIScanFastChannelCount", Ath10k::regulatoryScanCountForMode(&scanPolicy, true), 32);
    setProperty("Ath10kWMIScanCountry", _wmiScan.scanCountryValid ? _wmiScan.scanCountry : "00");
    setProperty("Ath10kWMIScanChannelCount", Ath10k::regulatoryScanCount(&scanPolicy), 32);
    setProperty("Ath10kWMIScanMode", _wmiScan.connectedQuick ? "connected-fast" : (_wmiScan.generation == 0 ? "initial-fast" : "manual-full"));
    const bool activeProbe = _wmiScan.activeProbe;
    setProperty("Ath10kWMIScanPassive", !activeProbe);
    setProperty("Ath10kWMIScanActiveDwellMs", _wmiScan.connectedQuick ? 150u : (_connection.stage == Ath10k::LinkStage::Connected ? 150u : (_wmiScan.generation == 0 ? Ath10k::kWMIScanFastDwellMs : Ath10k::kWMIScanDwellMs)), 32);
    setProperty("Ath10kWMIScanQuickChannelCount", _wmiScan.connectedQuick ? Ath10k::regulatoryScanCountForModeBand(&scanPolicy, true, _wmiScan.connectedBand, activeProbe) : 0, 32);
    setProperty("Ath10kWMIScanBand", _wmiScan.connectedQuick ? "2.4GHz+5GHz" : "both");
    setProperty("Ath10kWMIScanHostTimeoutMs", Ath10k::kWMIScanHostMs, 32);
    setProperty("Ath10kWMIScanStopTimeoutMs", Ath10k::kWMIScanStopHostMs, 32);
    setProperty("Ath10kWMIScanPowerHalfDbm", Ath10k::kWMIScanPowerHalfDbm, 32);
    setProperty("Ath10kWMIScanPowerSource", "regdb-country-board-fw-bounds-and-host-ceiling");
    setProperty("Ath10kWMIScanChannelInfoCount", _wmiScan.channelInfoCount, 32);
    setProperty("Ath10kWMIScanChannelInfoErrors", _wmiScan.channelInfoErrors, 32);
    setProperty("Ath10kWMIScanChannelInfoMask", _wmiScan.channelInfoMask, 64);
    for (UInt32 i = 0; i < Ath10k::kWMIScanChannelCount; ++i) {
        if (!_wmiScan.channels[i].count)
            continue;
        for (UInt32 which = 0; which < 2; ++which) {
            const auto &sample = which ? _wmiScan.channels[i] : _wmiScan.firstChannels[i];
            char key[64] {}, value[256] {};
            // Existing ChannelN key remains the latest snapshot; First is immutable.
            snprintf(key, sizeof(key), "Ath10kWMIScanChannel%u%s", Ath10k::wmiScanChannel(i), which ? "" : "First");
            const long long noise = sample.noise & 0x80000000u ? static_cast<long long>(sample.noise) - 0x100000000LL : sample.noise;
            snprintf(value, sizeof(value), "freq=%u samples=%u errors=%u err-code=%u flags=0x%x noise=%lld clear=%u cycles=%u rx-frames-present=%u rx-frames=%u",
                     Ath10k::wmiScanFrequency(i), sample.count, sample.errors, sample.errorCode, sample.flags, noise,
                     sample.clear, sample.cycles, sample.rxFramesPresent ? 1u : 0u, sample.rxFrames);
            setProperty(key, value);
        }
    }
    setProperty("Ath10kWMIScanMgmtCount", _wmiScan.mgmtCount, 32);
    setProperty("Ath10kWMIScanMgmtBytes", _wmiScan.mgmtBytes, 32);
    setProperty("Ath10kBSSLastReject", Ath10k::bssRejectName(_wmiBSS.lastReject));
    for (UInt32 i = 0; i < Ath10k::BSSRejectCount; ++i) {
        char key[40] {};
        snprintf(key, sizeof(key), "Ath10kBSSReject%u", i);
        char value[96] {};
        snprintf(value, sizeof(value), "%s count=%u", Ath10k::bssRejectName(i), _wmiBSS.rejects[i]);
        setProperty(key, value);
    }
    setProperty("Ath10kHTTRxIndications", _rxSetup.rxIndications, 32);
    setProperty("Ath10kHTTRxBatchMax", _rxSetup.batchMax, 32);
    setProperty("Ath10kHTTRxBatchCalls", _rxSetup.batchCalls, 32);
    setProperty("Ath10kHTTRxBudgetHits", _rxSetup.budgetHits, 32);
    // P1-04：每轮服务的时间预算、按类处理量、让出次数与最长饥饿时间。
    setProperty("Ath10kRuntimeServiceBudgetUs", Ath10k::kRuntimeServiceBudgetUs, 32);
    setProperty("Ath10kRuntimeServicePasses", _service.stats.passes, 32);
    setProperty("Ath10kRuntimeServiceLastPassUs", _service.stats.lastPassUs, 32);
    setProperty("Ath10kRuntimeServiceMaxPassUs", _service.stats.maxPassUs, 32);
    setProperty("Ath10kRuntimeServiceTruncatedPasses", _service.stats.truncatedPasses, 32);
    setProperty("Ath10kRuntimeServiceTruncationsWMI", _service.stats.truncations[0], 32);
    setProperty("Ath10kRuntimeServiceTruncationsRX", _service.stats.truncations[1], 32);
    setProperty("Ath10kRuntimeServiceTruncationsTX", _service.stats.truncations[2], 32);
    setProperty("Ath10kRuntimeServiceServedWMI", _service.stats.lastServed[0], 32);
    setProperty("Ath10kRuntimeServiceServedRX", _service.stats.lastServed[1], 32);
    setProperty("Ath10kRuntimeServiceServedTX", _service.stats.lastServed[2], 32);
    setProperty("Ath10kRuntimeServiceMaxServedWMI", _service.stats.maxServed[0], 32);
    setProperty("Ath10kRuntimeServiceMaxServedRX", _service.stats.maxServed[1], 32);
    setProperty("Ath10kRuntimeServiceMaxServedTX", _service.stats.maxServed[2], 32);
    setProperty("Ath10kRuntimeServiceMaxStarvedMsWMI", _service.stats.maxStarvedMs[0], 32);
    setProperty("Ath10kRuntimeServiceMaxStarvedMsRX", _service.stats.maxStarvedMs[1], 32);
    setProperty("Ath10kRuntimeServiceMaxStarvedMsTX", _service.stats.maxStarvedMs[2], 32);
    setProperty("Ath10kRuntimeServiceReschedules", _runtimeIRQReschedules, 32);
    setProperty("Ath10kHTTRxPendingHigh", _rxSetup.pendingHigh, 32);
    setProperty("Ath10kWMIRuntimePollIntervalMs", _wmiLive.pollIntervalMs, 32);
    setProperty("Ath10kHTTRxPendingMPDUs", _rxSetup.pendingMPDUs, 32);
    setProperty("Ath10kHTTRxPaddrIndications", _rxSetup.paddrIndications, 32);
    setProperty("Ath10kHTTRxMode", _rxSetup.rxMode, 32);
    setProperty("Ath10kHTTRxRecycled", _rxSetup.recycled, 32);
    setProperty("Ath10kHTTRxDiscardedMPDUs", _rxSetup.discardedMPDUs, 32);
    setProperty("Ath10kHTTRxCompletionNotDone", _rxSetup.rxCompletionNotDone, 32);
    setProperty("Ath10kHTTRxCompletionWaits", _rxSetup.rxCompletionWaits, 32);
    setProperty("Ath10kHTTRxDoneConsecutiveWaits", _rxSetup.rxDoneConsecutiveWaits, 32);
    setProperty("Ath10kHTTRxDoneTimeouts", _rxSetup.rxDoneTimeouts, 32);
    setProperty("Ath10kHTTRxDoneLastBuffer", _rxSetup.rxDoneLastBuffer, 32);
    setProperty("Ath10kHTTRxDoneLastAttention", _rxSetup.rxDoneLastAttention, 32);
    setProperty("Ath10kHTTRxDoneFirstBuffer", _rxSetup.rxDoneFirstBuffer, 32);
    setProperty("Ath10kHTTRxDoneFirstAttention", _rxSetup.rxDoneFirstAttention, 32);
    setProperty("Ath10kHTTRxDoneFirstInfo", _rxSetup.rxDoneFirstInfo, 32);
    setProperty("Ath10kHTTRxDoneLastInfo", _rxSetup.rxDoneLastInfo, 32);
    setProperty("Ath10kHTTRxDoneScanLastBuffer", _rxSetup.rxDoneScanLastBuffer, 32);
    setProperty("Ath10kHTTRxDoneScanLastAttention", _rxSetup.rxDoneScanLastAttention, 32);
    setProperty("Ath10kHTTRxRingHostWriteIndex", _rxSetup.ringHostWriteIndex, 32);
    setProperty("Ath10kHTTRxRingFirstAddress", _rxSetup.ringFirstAddress, 32);
    setProperty("Ath10kHTTRxRingLastAddress", _rxSetup.ringLastAddress, 32);
    setProperty("Ath10kBSSCapacity", Ath10k::kWMIBSSMax, 32);
    setProperty("Ath10kBSSCount", _wmiBSS.count, 32);
    setProperty("Ath10kBSSAccepted", _wmiBSS.accepted, 32);
    setProperty("Ath10kBSSMalformed", _wmiBSS.malformed, 32);
    setProperty("Ath10kBSSRxErrors", _wmiBSS.rxErrors, 32);
    setProperty("Ath10kBSSIgnored", _wmiBSS.ignored, 32);
    setProperty("Ath10kBSSOverflow", _wmiBSS.overflow, 32);
    setProperty("Ath10kBSSHiddenDropped", _wmiBSS.hiddenDropped, 32);
    setProperty("Ath10kBSSUnsupportedDropped", _wmiBSS.unsupportedDropped, 32);
    setProperty("Ath10kBSSBeacons", _wmiBSS.beacons, 32);
    setProperty("Ath10kBSSProbeResponses", _wmiBSS.probeResponses, 32);
    setProperty("Ath10kBSSLastStatus", _wmiBSS.lastStatus, 32);
    setProperty("Ath10kBSSLastChannel", _wmiBSS.lastChannel, 32);
    setProperty("Ath10kBSSLastBytes", _wmiBSS.lastBytes, 32);
    // 邻近 AP 的 SSID/BSSID 是隐私数据，IORegistry 默认对所有本地用户可读，
    // 因此明细默认不发布，只留统计计数；需要现场调试时用 Info.plist 的
    // Ath10kPublishBSSDetails=true 显式打开。配套 App 走 UserClient 的 BSS
    // 请求拿列表，不依赖这些属性。
    setProperty("Ath10kPublishBSSDetails", _publishBSSDetails);
    for (UInt32 i = 0; _publishBSSDetails && i < _wmiBSS.count && i < Ath10k::kWMIBSSMax; ++i) {
        const auto &entry = _wmiBSS.entries[i];
        char ssid[129] {};
        Ath10k::formatWMISSID(entry, ssid);
        char key[24] {};
        snprintf(key, sizeof(key), "Ath10kBSS%u", i);
        char value[384] {};
        snprintf(value, sizeof(value), "bssid=%02x:%02x:%02x:%02x:%02x:%02x ssid=\"%s\" hidden=%u rx-channel=%u advertised-channel=%u snr=%u privacy=%u rsn-ie=%u wpa-ie=%u seen=%u",
                 entry.bssid[0], entry.bssid[1], entry.bssid[2], entry.bssid[3], entry.bssid[4], entry.bssid[5],
                 ssid, entry.hidden, entry.rxChannel, entry.advertisedChannel, entry.snr,
                 entry.privacy, entry.rsnPresent, entry.wpaPresent, entry.seen);
        setProperty(key, value);
    }

    setProperty("Ath10kWMIEchoAttempted", _wmiEcho.attempted);
    setProperty("Ath10kWMIEchoSubmitted", _wmiEcho.submitted);
    setProperty("Ath10kWMIEchoTxConsumed", _wmiEcho.txConsumed);
    setProperty("Ath10kWMIEchoReplyReceived", _wmiEcho.replyReceived);
    setProperty("Ath10kWMIEchoCreditReturned", _wmiEcho.creditReturned);
    setProperty("Ath10kWMIEchoSucceeded", _wmiEcho.completed);
    setProperty("Ath10kWMIEchoTxDMAOwned", _wmiEcho.txOwned);
    setProperty("Ath10kWMIEchoStatus", _wmiEcho.status);
    setProperty("Ath10kWMIEchoCookie", (UInt64)_wmiEcho.cookie, 64);
    setProperty("Ath10kWMIEchoElapsedMs", _wmiEcho.elapsedMs, 64);
    setProperty("Ath10kWMIRuntimeAttempted", _wmiLive.attempted);
    setProperty("Ath10kWMIRuntimePrepared", _wmiLive.prepared);
    setProperty("Ath10kWMIRuntimeActive", _wmiLive.active);
    setProperty("Ath10kWMIRuntimeStatus", _wmiLive.status);
    setProperty("Ath10kWMIRuntimeLastStopReason", g_wmiRuntimeLastStopReason);
    setProperty("Ath10kWMIRuntimeStateRetries", (UInt64)_wmiLive.stateRetries, 32);
    setProperty("Ath10kWMIRuntimeStateRetryReason", _wmiLive.stateRetryReason ? _wmiLive.stateRetryReason : "none");
    setProperty("Ath10kWMIRuntimeRepostPending", _wmiLive.ce1RepostPending || _wmiLive.ce2RepostPending);
    setProperty("Ath10kWMIRuntimeMode", _wmiLive.active ? (_runtimeIRQArmed ? (_irqMessaged ? "msi-worker-with-timer" : "intx-worker-with-timer") : "polling") : "inactive");
    setProperty("Ath10kRuntimeStatus", _runtimeStatus);
    setProperty("Ath10kRuntimeActive", _runtimeActive);
    setProperty("Ath10kIRQEnabled", _irqEnabled);
    // IRQ ownership is handed from the bootstrap IOPCI handler to the
    // runtime IOFilterInterruptEventSource. Publish both sides explicitly:
    // Ath10kIRQEnabled remains the bootstrap-handler state and may be No
    // while the runtime MSI/INTx worker is active.
    setProperty("Ath10kBootstrapIRQEnabled", _irqEnabled);
    setProperty("Ath10kRuntimeIRQEventSourcePresent", _runtimeIRQ != nullptr);
    setProperty("Ath10kRuntimeIRQMetadataValid", _runtimeIRQMetadataValid);
    setProperty("Ath10kRuntimeIRQAutoDisable", _runtimeIRQAutoDisable);
    setProperty("Ath10kRuntimeIRQProviderType", (UInt64)(_runtimeIRQProviderType < 0 ? 0xffffffffu : (UInt32)_runtimeIRQProviderType), 32);
    setProperty("Ath10kRuntimeIRQProviderTypeName", _runtimeIRQProviderType == kIOInterruptTypeLevel ? "level" : (_runtimeIRQProviderType == kIOInterruptTypeEdge ? "edge" : ((_runtimeIRQProviderType & kIOInterruptTypePCIMessaged) ? "pci-messaged" : "unknown")));
    setProperty("Ath10kRuntimeIRQArmed", _runtimeIRQArmed);
    setProperty("Ath10kRuntimeIRQMaskFailed", _runtimeIRQLock && runtimeIRQMaskFailure());
    setProperty("Ath10kRuntimeInterruptsEnabled", _runtimeInterruptsEnabled);
    setProperty("Ath10kRuntimeIRQMode", _runtimeIRQArmed ? (_irqMessaged ? "msi-worker" : "intx-worker") : (_wmiLive.active ? "polling" : "inactive"));
    setProperty("Ath10kWMIRuntimePollCount", (UInt64)_wmiLive.polls, 32);
    setProperty("Ath10kWMIRuntimeRxCount", (UInt64)_wmiLive.rxCount, 32);
    setProperty("Ath10kWMIRuntimeBudgetHits", (UInt64)_wmiLive.budgetHits, 32);
    setProperty("Ath10kWMIRuntimeLastEventID", (UInt64)_wmiLive.lastEventId, 32);
    setProperty("Ath10kWMIRuntimeLastRxBytes", (UInt64)_wmiLive.lastBytes, 32);
    setProperty("Ath10kWMIRuntimeStatsCount", (UInt64)_wmiEvents.statsCount, 32);
    setProperty("Ath10kWMIRuntimeStatsBytes", (UInt64)_wmiEvents.statsBytes, 32);
    setProperty("Ath10kWMIRuntimeDiagnosticCount", (UInt64)_wmiEvents.diagCount, 32);
    setProperty("Ath10kWMIRuntimeDiagSupportedCount", (UInt64)_wmiEvents.diagSupportedCount, 32);
    setProperty("Ath10kWMIRuntimeDiagSupportedEntries", (UInt64)_wmiEvents.diagSupportedEntries, 32);
    setProperty("Ath10kWMIRuntimePackageIDCount", (UInt64)_wmiEvents.pkgIdCount, 32);
    setProperty("Ath10kWMIRuntimePackageID", (UInt64)_wmiEvents.pkgId, 32);
    setProperty("Ath10kWMICreditsAvailable", (UInt64)_wmi.credits.available, 32);
    setProperty("Ath10kWMICreditsOutstanding", (UInt64)_wmi.credits.outstanding, 32);
}

