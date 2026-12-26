bool Ath10kPCIDevice::bmiLZStreamStart(UInt32 address)
{
    if (!_otpAttempted || !_bmiBoardUploadSucceeded || !_bmiBoardInitVerified || _otpStreamClosed || _otpExecuteAttempted)
        return false;
    if (address == Ath10k::kQCA6174OTPLoadAddress) {
        if (_otpStreamStarted)
            return false;
    } else if (address == 0) {
        if (!_otpStreamStarted || _otpWireBytesSent != ((payload().kOTPSize + 3u) & ~3u))
            return false;
    } else {
        return false;
    }
    const Ath10k::BMILZStreamStartRequest request { Ath10k::kBMILZStreamStart, address };
    if (!bmiSendOnly(&request, sizeof(request)))
        return false;
    if (address == 0)
        _otpStreamClosed = true;
    else
        _otpStreamStarted = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: OTP LZ_STREAM_START COMPLETE address=0x%08x flush=%s\n",
                      address, address == 0 ? "yes" : "no");
    return true;
}

bool Ath10kPCIDevice::bmiLZData(const UInt8 *data, UInt32 length)
{
    const UInt32 paddedSize = (payload().kOTPSize + 3u) & ~3u;
    if (!data || length == 0 || (length & 3u) || !_otpStreamStarted || _otpStreamClosed || _otpExecuteAttempted || _otpWireBytesSent > paddedSize || length > paddedSize - _otpWireBytesSent)
        return false;
    UInt32 offset = 0;
    while (offset < length) {
        Ath10k::BMILZDataRequest request {};
        UInt32 consumed = 0;
        const UInt32 wireSize = Ath10k::buildBMILZDataRequest(request, data + offset,
                                                              length - offset, consumed);
        if (!wireSize || !bmiSendOnly(&request, wireSize)) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: OTP LZ_DATA FAILED sent=%u command=%u\n",
                              _otpWireBytesSent, _otpLZDataCommands + 1);
            return false;
        }
        offset += consumed;
        _otpWireBytesSent += consumed;
        ++_otpLZDataCommands;
    }
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: OTP LZ_DATA COMPLETE wire-bytes=%u commands=%u\n",
                      _otpWireBytesSent, _otpLZDataCommands);
    return true;
}

bool Ath10kPCIDevice::runBMIOtpTest()
{
    if (_otpAttempted)
        return false; // No retry or second execution within the same bring-up.
    _otpStatus = "prerequisite-mismatch";
    if (!_bmiBoardUploadSucceeded || !_bmiBoardReadbackSucceeded || !_bmiBoardInitVerified || !_bmiBoardPrereqSucceeded || _bmiTransferUncertain || _dmaQuarantine || !payloadMatchesTarget() || payload().kOTPSize == 0) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: OTP BLOCKED: verified board/profile required\n");
        return false;
    }
    _otpAttempted = true;
    _otpStatus = "lz-start-failed";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: OTP BEGIN bytes=%u sha256=%s load=0x%08x execute-param=0x%08x ignore-result-feature=%s\n",
                      payload().kOTPSize, payload().kOTPSHA256,
                      Ath10k::kQCA6174OTPLoadAddress, Ath10k::kQCA6174OTPExecuteParam,
                      payload().kOTPIgnoreResult ? "yes" : "no");
    if (!bmiLZStreamStart(Ath10k::kQCA6174OTPLoadAddress))
        return false;

    // Match Linux ath10k_bmi_fast_download: aligned head, a separate zero-
    // padded trailer, then START(0) to finish the stream and flush caches.
    const UInt32 head = payload().kOTPSize & ~3u;
    const UInt32 tail = payload().kOTPSize - head;
    _otpStatus = "lz-data-failed";
    if (head && !bmiLZData(payload().kOTP, head))
        return false;
    if (tail) {
        UInt8 trailer[4] {};
        bcopy(payload().kOTP + head, trailer, tail);
        if (!bmiLZData(trailer, sizeof(trailer)))
            return false;
    }
    _otpStatus = "lz-flush-failed";
    if (!bmiLZStreamStart(0))
        return false;
    _otpDownloadSucceeded = true;

    const Ath10k::BMIExecuteRequest request { Ath10k::kBMIExecute,
                                              Ath10k::kQCA6174OTPLoadAddress, Ath10k::kQCA6174OTPExecuteParam };
    UInt32 result = 0xffffffffu;
    UInt32 responseBytes = sizeof(result);
    _otpExecuteAttempted = true;
    _otpStatus = "execute-transport-failed";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: OTP BMI_EXECUTE BEGIN addr=0x%08x param=0x%08x\n", request.address, request.parameter);
    if (!bmiExchange(&request, sizeof(request), &result, responseBytes))
        return false;
    _otpExecuteResponseBytes = responseBytes;
    if (responseBytes != sizeof(result)) {
        _otpStatus = "execute-response-size-invalid";
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: OTP BMI_EXECUTE invalid response bytes=%u\n", responseBytes);
        return false;
    }
    _otpExecuteSucceeded = true; // Transport/ABI completion, not calibration proof.
    _otpResult = result;
    _otpResultAccepted = Ath10k::otpResultAccepted(result, payload().kOTPIgnoreResult);
    _otpResultIgnored = result != 0 && payload().kOTPIgnoreResult;
    _otpStatus = !_otpResultAccepted ? "otp-result-rejected" : (_otpResultIgnored ? "returned-nonzero-accepted-by-firmware" : "returned-zero");
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: OTP BMI_EXECUTE COMPLETE result=0x%08x accepted=%s nonzero-ignored=%s status=%s\n",
                      result, _otpResultAccepted ? "yes" : "no",
                      _otpResultIgnored ? "yes" : "no", _otpStatus);
    return _otpResultAccepted;
}

