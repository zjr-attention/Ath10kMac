bool Ath10kPCIDevice::waitForTargetInit()
{
    const bool ready = [&]() -> bool {
        _targetInitWaitAttempted = true;
        _targetInitWaitSucceeded = false;
        _targetInitWaitMs = 0;
        _fwIndicatorEventPending = false;
        _fwIndicatorNonZeroSeen = false;
        _fwIndicatorSampleCount = 0;
        _fwIndicatorChangeCount = 0;

        const UInt32 offset = Ath10k::kQca6174RegisterLayout.fwIndicatorAddress;
        UInt32 value = 0xffffffffu;
        UInt32 lastValue = 0xffffffffu;

        if (_regs.read32(offset, value))
            _fwIndicatorBefore = value;

        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target-init wait begin FW_INDICATOR=0x%08x timeout=%u ms poll=%u ms irq-mode=%s\n",
                          offset, Ath10k::kTargetInitTimeoutMs, Ath10k::kTargetInitPollMs,
                          _irqMessaged ? "MSI" : "legacy");

        UInt32 elapsed = 0;
        while (elapsed <= Ath10k::kTargetInitTimeoutMs) {
            if (!_regs.read32(offset, value)) {
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target-init ERROR FW_INDICATOR MMIO read failed\n");
                _fwIndicatorAfter = 0xffffffffu;
                return false;
            }

            ++_fwIndicatorSampleCount;
            _fwIndicatorAfter = value;
            if (value != 0 && value != 0xffffffffu)
                _fwIndicatorNonZeroSeen = true;
            if (value != lastValue) {
                if (lastValue != 0xffffffffu)
                    ++_fwIndicatorChangeCount;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target-init indicator change elapsed=%u ms value=0x%08x\n",
                                  elapsed, value);
                lastValue = value;
            } else {
                const bool checkpoint = elapsed == 10 || elapsed == 50 || elapsed == 100 || elapsed == 250 || elapsed == 500 || elapsed == 1000 || elapsed == 1500 || elapsed == 2000 || elapsed == 2500 || elapsed == 3000;
                if (checkpoint)
                    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target-init indicator sample elapsed=%u ms value=0x%08x\n",
                                      elapsed, value);
            }

            if (value != 0xffffffffu) {
                if (value & Ath10k::kFwIndicatorEventPending) {
                    _fwIndicatorEventPending = true;
                    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target-init ERROR event-pending indicator=0x%08x elapsed=%u ms\n",
                                      value, elapsed);
                    return false;
                }

                if (value & Ath10k::kFwIndicatorInitialized) {
                    _targetInitWaitSucceeded = true;
                    _targetInitWaitMs = elapsed;
                    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target-init READY indicator=0x%08x elapsed=%u ms samples=%u changes=%u\n",
                                      value, elapsed, _fwIndicatorSampleCount, _fwIndicatorChangeCount);
                    return true;
                }
            }

            if (elapsed == Ath10k::kTargetInitTimeoutMs)
                break;

            if (!_irqMessaged && value != 0xffffffffu) {
                // Linux's INTx target/BAR initialization race workaround. PCI
                // Interrupt Disable remains set while the bootstrap is polled.
                UInt32 flush = 0;
                const UInt32 mask = Ath10k::kPCIeIntrFirmwareMask | Ath10k::kPCIeIntrCEMaskAll;
                const UInt32 enable = Ath10k::socCoreOffset(Ath10k::kQca6174RegisterLayout, Ath10k::kPCIeIntrEnableAddress);
                if (!_regs.write32(enable, mask) || !_regs.read32(enable, flush) || flush != mask)
                    return false;
            }
            IOSleep(Ath10k::kTargetInitPollMs);
            elapsed += Ath10k::kTargetInitPollMs;
            if (elapsed > Ath10k::kTargetInitTimeoutMs)
                elapsed = Ath10k::kTargetInitTimeoutMs;
        }

        _targetInitWaitMs = elapsed;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target-init TIMEOUT indicator=0x%08x elapsed=%u ms samples=%u changes=%u nonzero-seen=%s\n",
                          _fwIndicatorAfter, elapsed, _fwIndicatorSampleCount,
                          _fwIndicatorChangeCount, _fwIndicatorNonZeroSeen ? "yes" : "no");
        return false;
    }();
    // Always mask and clear on departure, including timeout/crash. The PCI
    // command may be restored during cleanup, so no stale level may remain.
    if (!_irqMessaged) {
        UInt32 flush = 0;
        const auto &l = Ath10k::kQca6174RegisterLayout;
        const bool masked = _regs.write32(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress), 0) && _regs.write32(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrClearAddress), Ath10k::kPCIeIntrFirmwareMask | Ath10k::kPCIeIntrCEMaskAll) && _regs.read32(Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress), flush) && flush == 0;
        if (!masked) {
            _targetInitWaitSucceeded = false;
            _dmaQuarantine = true;
            return false;
        }
    }
    return ready;
}

