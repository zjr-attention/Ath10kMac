bool Ath10kPCIDevice::runBMIGetTargetInfoTest()
{
    _bmiAttempted = true;
    _bmiSucceeded = false;
    _bmiGetTargetInfoAttempted = true;
    _bmiGetTargetInfoSucceeded = false;
    _bmiPipeValidationAttempted = false;
    _bmiPipeStructuralValidationSucceeded = false;
    _bmiPipeStrictValidationMismatch = false;
    _bmiTransferUncertain = false;
    _bmiTimedOut = false;
    _bmiRequestLength = sizeof(UInt32);
    _bmiResponseLength = 0;
    _bmiTargetInfoLength = 0xffffffffu;
    _bmiTargetVersion = 0xffffffffu;
    _bmiTargetType = 0xffffffffu;
    _bmiWaitUs = 0;
    _bmiCompletedBytes = 0;
    _bmiWakeAtTimeout = _bmiRTCAtTimeout = 0xffffffffu;

    _bmiROMStatus = 0;
    _bmiROMCore = _bmiROMFW = _bmiROMWord = 0xffffffffu;
    _bmiROMVersion = _bmiROMType = 0xffffffffu;
    _bmiROMResponseCandidate = _bmiROMCE1Stable = false;
    _bmiROMCE1DescriptorCPU = _bmiROMCE1Address = _bmiROMCE1Bytes = _bmiROMCE1Flags = 0;
    _bmiROMCoreRead = _bmiROMFWRead = _bmiROMStable = false;
    _bmiROMDescriptorCPU = _bmiROMBufferCPU = _bmiROMDescriptorAddress = 0;
    _bmiROMDescriptorBytes = _bmiROMDescriptorFlags = _bmiROMSlot = _bmiROMReadCount = 0;
    _bmiEvidenceEntered = _bmiEvidenceCondition = false;
    _bmiEvidenceRequestLength = 0;
    _bmiEvidenceCommand = 0xffffffffu;
    bzero(_bmiEvidenceCaptured, sizeof(_bmiEvidenceCaptured));
    bzero(_bmiEvidenceDescriptor, sizeof(_bmiEvidenceDescriptor));
    bzero(_bmiEvidenceCE, sizeof(_bmiEvidenceCE));
    bzero(_bmiMiscStatus, sizeof(_bmiMiscStatus));
    bzero(_bmiMiscRead, sizeof(_bmiMiscRead));
    _bmiROMPreStatus = _bmiROMPreDescriptorCPU = _bmiROMPreBufferCPU = 0;
    _bmiROMPreStable = false;
    bzero(_bmiROMPreWords, sizeof(_bmiROMPreWords));

    UInt32 command = Ath10k::kBMIGetTargetInfo;
    Ath10k::BMIGetTargetInfoResponse response {};
    UInt32 responseLength = sizeof(response);

    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI_GET_TARGET_INFO begin command=%u req-bytes=%u resp-cap=%u CE0=H2T CE1=T2H timeout=%u us\n",
                      command, (UInt32)sizeof(command), responseLength,
                      Ath10k::kBMICommunicationTimeoutUs);

    if (!bmiExchange(&command, sizeof(command), &response, responseLength)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI_GET_TARGET_INFO ERROR transport failed\n");
        return false;
    }

    _bmiResponseLength = responseLength;
    if (responseLength < sizeof(response)) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI_GET_TARGET_INFO ERROR short response=%u expected-at-least=%lu\n",
                          responseLength, (unsigned long)sizeof(response));
        return false;
    }

    _bmiTargetInfoLength = response.length;
    _bmiTargetVersion = response.version;
    _bmiTargetType = response.type;
    if (response.length != sizeof(response) || response.type != 8 || !response.version || response.version == 0xffffffffu || (payload().available && !payloadMatchesTarget())) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: BMI_GET_TARGET_INFO rejected ROM identity len=%u version=0x%08x type=%u; board/OTP/firmware remain blocked\n",
                          response.length, response.version, response.type);
        return false;
    }
    _bmiGetTargetInfoSucceeded = true;
    _bmiSucceeded = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: BMI_GET_TARGET_INFO COMPLETE response-bytes=%u target-len=0x%08x version=0x%08x type=0x%08x\n",
                      responseLength, _bmiTargetInfoLength, _bmiTargetVersion, _bmiTargetType);
    return true;
}

