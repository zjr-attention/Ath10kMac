bool Ath10kPCIDevice::wakeTarget(bool &assertedWake)
{
    assertedWake = false;
    const auto &layout = Ath10k::kQca6174RegisterLayout;
    const UInt32 rtcOffset = Ath10k::rtcStateOffset(layout);
    const UInt32 wakeOffset = Ath10k::socWakeOffset(layout);

    if (!_regs.read32(rtcOffset, _rtcStateBefore)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target wake ERROR cannot read RTC_STATE offset=0x%08x\n",
                          rtcOffset);
        return false;
    }

    const UInt32 beforeState = Ath10k::rtcStateValue(_rtcStateBefore);
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target RTC_STATE before=0x%08x state=%u expected-on=%u\n",
                      _rtcStateBefore, beforeState, layout.rtcStateValueOn);

    // RTC=ON describes the current state, not ownership of a wake request.
    // Linux __ath10k_pci_wake() asserts SOC_WAKE even when already awake.
    _targetWasAlreadyAwake = beforeState == layout.rtcStateValueOn;

    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target wake assert offset=0x%08x value=0x%08x\n",
                      wakeOffset, Ath10k::kPcieSocWakeMask);
    if (!_regs.write32(wakeOffset, Ath10k::kPcieSocWakeMask)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target wake ERROR cannot write SOC_WAKE\n");
        return false;
    }
    assertedWake = true;

    UInt32 totalDelay = 0;
    UInt32 currentDelay = 5;
    UInt32 rtcValue = 0xffffffffu;

    while (totalDelay < Ath10k::kWakeTimeoutUs) {
        if (!_regs.read32(rtcOffset, rtcValue)) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target wake ERROR RTC_STATE became unreadable\n");
            return false;
        }

        if (Ath10k::rtcStateValue(rtcValue) == layout.rtcStateValueOn) {
            _rtcStateAfter = rtcValue;
            _wakeDelayUs = totalDelay;
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target awake RTC_STATE=0x%08x delay=%u us%s\n",
                              rtcValue, totalDelay,
                              totalDelay > Ath10k::kWakeLateUs ? " (late)" : "");
            return true;
        }

        IODelay(currentDelay);
        totalDelay += currentDelay;
        if (currentDelay < 50)
            currentDelay += 5;
    }

    _rtcStateAfter = rtcValue;
    _wakeDelayUs = totalDelay;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target wake TIMEOUT RTC_STATE=0x%08x after=%u us\n",
                      rtcValue, totalDelay);
    return false;
}

void Ath10kPCIDevice::releaseTargetWake(bool assertedWake)
{
    if (!assertedWake)
        return;

    const UInt32 wakeOffset = Ath10k::socWakeOffset(Ath10k::kQca6174RegisterLayout);
    if (_regs.write32(wakeOffset, Ath10k::kPcieSocWakeReset))
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: target wake released; SOC_WAKE=0\n");
    else
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: target wake release ERROR\n");
}

