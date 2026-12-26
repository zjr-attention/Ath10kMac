bool Ath10kPCIDevice::bmiReadSOCRegister(UInt32 address, UInt32 &value)
{
    if (!_bmiGetTargetInfoSucceeded || _boot.bmiClosed || (address & 3))
        return false;
    const Ath10k::BMIReadSOCRequest request { Ath10k::kBMIReadSOCRegister, address };
    UInt32 bytes = sizeof(value);
    value = 0;
    return bmiExchange(&request, sizeof(request), &value, bytes) && bytes == sizeof(value);
}
bool Ath10kPCIDevice::bmiWriteSOCRegister(UInt32 address, UInt32 value)
{
    if (!_bmiGetTargetInfoSucceeded || !_bmiBoardPrereqSucceeded || _boot.bmiClosed || (address & 3))
        return false;
    const Ath10k::BMIWriteSOCRequest request { Ath10k::kBMIWriteSOCRegister, address, value };
    return bmiSendOnly(&request, sizeof(request));
}
bool Ath10kPCIDevice::bmiWritePLLWord(UInt32 address, UInt32 value)
{
    // Linux qca6174_regs: three fixed RAM words, written before board upload.
    // bmiWriteMemory deliberately remains restricted to board RAM/init flag.
    const bool profile = _selectedHw && _selectedHw->targetCpuFrequencyHz == 176000000 && ((_selectedHw->deviceId == Ath10k::kQCA6174Device && _selectedHw->chipRevision == Ath10k::kQCA6174Hw32ChipRev) || (_selectedHw->deviceId == Ath10k::kQCA9377Device && _selectedHw->chipRevision == Ath10k::kQCA9377Hw11ChipRev));
    if (!profile || !_bmiGetTargetInfoSucceeded || !_bmiBoardPrereqSucceeded || !payloadMatchesTarget() || _boot.bmiClosed || _bmiTransferUncertain || _dmaQuarantine || !_pll.attempted || _pll.complete)
        return false;
    const bool parameter = (_pll.step == 5 && address == 0x404028 && value == 1) || (_pll.step == 12 && address == 0x404020 && value == 1) || (_pll.step == 13 && address == 0x404024 && value == _selectedHw->targetCpuFrequencyHz);
    if (!parameter)
        return false;
    Ath10k::BMIWriteMemoryRequest request {};
    UInt32 consumed = 0;
    const UInt32 bytes = Ath10k::buildBMIWriteRequest(request, address,
                                                      reinterpret_cast<const UInt8 *>(&value), sizeof(value), consumed);
    if (bytes != 16 || consumed != sizeof(value) || !bmiSendOnly(&request, bytes))
        return false;
    ++_bmiWriteMemoryTransactionCount;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: PLL BMI_WRITE_MEMORY complete addr=0x%08x value=0x%08x step=%u\n", address, value, _pll.step);
    return true;
}
bool Ath10kPCIDevice::configureTargetPLL()
{
    if (!_selectedHw || !_bmiGetTargetInfoSucceeded || !_bmiBoardPrereqSucceeded)
        return false;
    const bool ok = Ath10k::configurePLL(_pll, _selectedHw->targetCpuFrequencyHz, [this](UInt32 a, UInt32 &v) { return bmiReadSOCRegister(a, v); }, [this](UInt32 a, UInt32 v) { return bmiWriteSOCRegister(a, v); }, [this](UInt32 a, UInt32 v) { return bmiWritePLLWord(a, v); }, [](UInt32 us) { IODelay(us); }, []() -> UInt64 {uint64_t t=0,n=0;clock_get_uptime(&t);absolutetime_to_nanoseconds(t,&n);return n/1000; });
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: PLL %s profile=%s ref=%u ref-hz=%u step=%u polls=%u\n",
                      _pll.status, _selectedHw->targetRevision, _pll.reference, _pll.referenceHz, _pll.step, _pll.polls);
    return ok;
}
