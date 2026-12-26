bool Ath10kPCIDevice::stopDMAForRelease(bool forceIsolation)
{
    const bool clean = (!_cePipesProgrammed && !_runtimeActive && !_runtimeInterruptsEnabled && !_connection.wmiOwned && !_connection.txOwned && !_ceDiagTransferUncertain && !_bmiTransferUncertain && !_rxSetup.txOwned && !_rxSetup.ringOwned && !_htcControlExchangeUncertain && !_wmi.rxOwned && !_wmiInit.txOwned && !_wmiInit.hostMemoryOwned && !_wmiEcho.txOwned && !_wmiVdevCreate.txOwned && !_wmiRadio[0].txOwned && !_wmiRadio[1].txOwned && !_wmiRadio[2].txOwned && !_wmiRadio[3].txOwned && !_wmiRadio[4].txOwned && !_wmiScanChannels.txOwned && !_wmiScan.txOwned && !_boot.rxOwned && !_dmaQuarantine);
    if (clean && !forceIsolation)
        return true;
    // A failed boot/reset must not restore the original bus-master bit later.
    if (!clean)
        _dmaQuarantine = true;
    if (!_pci) {
        _dmaQuarantine = true;
        return false;
    }
    _pci->setBusMasterEnable(false);
    OSSynchronizeIO();
    IODelay(1000);
    const UInt16 command = _pci->configRead16(kIOPCIConfigCommand);
    if (command == 0xffffu || (command & 0x0004u)) {
        _dmaQuarantine = true;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: DMA release BLOCKED: cannot verify bus mastering disabled; mappings retained until reboot\n");
        return false;
    }
    return true;
}

