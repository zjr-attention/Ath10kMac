bool Ath10kPCIDevice::quiesceTargetAfterBMI()
{
    _bmiQuiesceAttempted = true;
    _bmiQuiesceSucceeded = false;

    if (!_pci) {
        _dmaQuarantine = true;
        return false;
    }

    // Stop any new device DMA before resetting/deprogramming CE rings.
    _pci->setBusMasterEnable(false);
    OSSynchronizeIO();
    IODelay(1000);
    const UInt16 command = _pci->configRead16(kIOPCIConfigCommand);
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI quiesce PCI bus mastering disabled command=0x%04x\n", command);

    if (command == 0xffffu || (command & 0x0004u) != 0) {
        _dmaQuarantine = true;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI quiesce ERROR bus mastering disable not verified; retaining DMA mappings\n");
        return false;
    }

    const bool resetOk = pulseColdResetForQuiesce();
    bool cleanupWakeAsserted = false;
    const bool wakeOk = wakeTarget(cleanupWakeAsserted);
    bool deinitOk = !_cePipesProgrammed;
    if (resetOk && wakeOk && _cePipesProgrammed)
        deinitOk = deinitCopyEnginePipes("post-BMI-quiesce-reset");
    releaseTargetWake(cleanupWakeAsserted);

    // Even if the BMI transaction timed out, bus mastering is already disabled
    // and a successful reset/deinit proves the DMA mappings are safe to release.
    if (resetOk && wakeOk && deinitOk) {
        _bmiTransferUncertain = false;
        _htcControlExchangeUncertain = false;
        _boot.rxOwned = false;
        _wmi.rxOwned = false;
        _rxSetup.txOwned = false;
        _rxSetup.ringOwned = false;
        _connection.txOwned = false;
        _connection.wmiOwned = false;
        _wmiInit.txOwned = false;
        _wmiInit.hostMemoryOwned = false;
        _wmiEcho.txOwned = false;
        _wmiVdevCreate.txOwned = false;
        for (auto &radio : _wmiRadio)
            radio.txOwned = false;
        _wmiScanChannels.txOwned = false;
        _wmiScan.txOwned = false;
        _bmiQuiesceSucceeded = true;
        // Keep _initConfigPersistent=true as historical telemetry: it was
        // intentionally kept applied through wake_target_cpu and BMI.
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI quiesce COMPLETE reset=yes wake=%s ce-deinit=yes DMA-safe=yes\n",
                          wakeOk ? "yes" : "no");
        return true;
    }

    _dmaQuarantine = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI quiesce FAILED reset=%s wake=%s ce-deinit=%s; PCI bus mastering remains disabled; REBOOT REQUIRED\n",
                      resetOk ? "yes" : "no", wakeOk ? "yes" : "no", deinitOk ? "yes" : "no");
    return false;
}

