bool Ath10kPCIDevice::bmiFirmwareLZStart(UInt32 address)
{
    if (!_fwAttempted || !_otpDownloadSucceeded || !_otpExecuteSucceeded || !_otpResultAccepted || _fwStreamClosed)
        return false;
    if (address == Ath10k::kQCA6174FirmwareLoadAddress) {
        if (_fwStreamStarted)
            return false;
    } else if (address == 0) {
        if (!_fwStreamStarted || _fwWireBytesSent != ((payload().kFirmwareSize + 3u) & ~3u))
            return false;
    } else {
        return false;
    }
    const Ath10k::BMILZStreamStartRequest request { Ath10k::kBMILZStreamStart, address };
    if (!bmiSendOnly(&request, sizeof(request)))
        return false;
    if (address == 0)
        _fwStreamClosed = true;
    else
        _fwStreamStarted = true;
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WLAN LZ_STREAM_START COMPLETE address=0x%08x flush=%s\n",
                      address, address == 0 ? "yes" : "no");
    return true;
}

bool Ath10kPCIDevice::bmiFirmwareLZData(const UInt8 *data, UInt32 length)
{
    const UInt32 paddedSize = (payload().kFirmwareSize + 3u) & ~3u;
    if (!data || length == 0 || (length & 3u) || !_fwStreamStarted || _fwStreamClosed || _fwWireBytesSent > paddedSize || length > paddedSize - _fwWireBytesSent)
        return false;
    UInt32 offset = 0;
    while (offset < length) {
        Ath10k::BMILZDataRequest request {};
        UInt32 consumed = 0;
        const UInt32 wireSize = Ath10k::buildBMILZDataRequest(request, data + offset,
                                                              length - offset, consumed);
        if (!wireSize || !bmiSendOnly(&request, wireSize)) {
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: WLAN LZ_DATA FAILED sent=%u command=%u\n",
                              _fwWireBytesSent, _fwLZDataCommands + 1);
            return false;
        }
        offset += consumed;
        _fwWireBytesSent += consumed;
        ++_fwLZDataCommands;
        if ((_fwLZDataCommands % 256u) == 0)
            ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WLAN LZ progress wire-bytes=%u/%u commands=%u\n",
                              _fwWireBytesSent, paddedSize, _fwLZDataCommands);
    }
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WLAN LZ_DATA COMPLETE wire-bytes=%u commands=%u\n",
                      _fwWireBytesSent, _fwLZDataCommands);
    return true;
}

bool Ath10kPCIDevice::verifyFirmwareSegments()
{
    _fwReadbackAttempted = true;
    for (UInt32 index = 0; index < payload().kFirmwareSegmentCount; ++index) {
        const auto &segment = payload().kFirmwareSegments[index];
        _fwFailedSegment = index;
        if (!segment.length || (segment.address & 3u) || segment.offset > payload().kFirmwareSize || segment.length > payload().kFirmwareSize - segment.offset || static_cast<UInt64>(segment.address) + ((static_cast<UInt64>(segment.length) + 3u) & ~3ull) > 0x100000000ull)
            return false;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: WLAN readback BEGIN segment=%u addr=0x%08x bytes=%u\n",
                          index, segment.address, segment.length);
        for (UInt32 offset = 0; offset < segment.length;) {
            UInt8 buffer[Ath10k::kBMIMaxDataSize] {};
            UInt32 count = segment.length - offset;
            if (count > sizeof(buffer))
                count = sizeof(buffer);
            // Read whole words; compare only the actual segment bytes. The
            // final SGMT segment has an odd length, and its RAM padding is
            // unspecified. Never compare the padding with a guessed value.
            const UInt32 readSize = (count + 3u) & ~3u;
            if (!bmiReadMemory(segment.address + offset, buffer, readSize))
                return false;
            const UInt8 *expected = payload().kFirmware + segment.offset + offset;
            if (memcmp(buffer, expected, count) != 0) {
                UInt32 differing = 0;
                while (differing < count && buffer[differing] == expected[differing])
                    ++differing;
                _fwMismatchAddress = segment.address + offset + differing;
                ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "Ath10kMac: WLAN readback MISMATCH segment=%u addr=0x%08x expected=%02x actual=%02x\n",
                                  index, _fwMismatchAddress, expected[differing], buffer[differing]);
                return false;
            }
            offset += count;
            _fwReadbackBytes += count;
        }
        ++_fwVerifiedSegments;
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "Ath10kMac: WLAN readback VERIFIED segment=%u bytes=%u total=%u\n",
                          index, segment.length, _fwReadbackBytes);
    }
    _fwFailedSegment = 0xffffffffu;
    _fwReadbackSucceeded = _fwVerifiedSegments == payload().kFirmwareSegmentCount && _fwReadbackBytes == payload().kFirmwareSegmentDataBytes;
    return _fwReadbackSucceeded;
}

bool Ath10kPCIDevice::runBMIFirmwareDownloadTest()
{
    if (_fwAttempted)
        return false; // No retry of a partially downloaded image.
    _fwStatus = "prerequisite-mismatch";
    if (!_bmiBoardUploadSucceeded || !_bmiBoardReadbackSucceeded || !_bmiBoardInitVerified || !_otpDownloadSucceeded || !_otpStreamClosed || !_otpExecuteSucceeded || !_otpResultAccepted || _bmiTransferUncertain || _ceDiagTransferUncertain || _dmaQuarantine || !payloadMatchesTarget()) {
        ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WLAN download BLOCKED: board/OTP/profile prerequisites\n");
        return false;
    }
    _fwAttempted = true;
    _fwStatus = "lz-start-failed";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WLAN BEGIN version=%s bytes=%u sha256=%s path=BMI-LZ otp-result=0x%08x otp-ignored=%s\n",
                      payload().kFirmwareVersion, payload().kFirmwareSize,
                      payload().kFirmwareSHA256, _otpResult, _otpResultIgnored ? "yes" : "no");
    // Linux's core.c also supports BMI LZ on hw3.2 (the fallback used by
    // ath10k_download_fw). Reuse the transport validated by the OTP milestone.
    if (!bmiFirmwareLZStart(Ath10k::kQCA6174FirmwareLoadAddress))
        return false;
    const UInt32 head = payload().kFirmwareSize & ~3u;
    const UInt32 tail = payload().kFirmwareSize - head;
    _fwStatus = "lz-data-failed";
    if (head && !bmiFirmwareLZData(payload().kFirmware, head))
        return false;
    if (tail) {
        UInt8 trailer[4] {};
        bcopy(payload().kFirmware + head, trailer, tail);
        if (!bmiFirmwareLZData(trailer, sizeof(trailer)))
            return false;
    }
    _fwStatus = "lz-flush-failed";
    if (!bmiFirmwareLZStart(0))
        return false;
    _fwDownloadSucceeded = true;

    _fwStatus = "post-download-bmi-failed";
    const UInt32 command = Ath10k::kBMIGetTargetInfo;
    Ath10k::BMIGetTargetInfoResponse response {};
    UInt32 responseLength = sizeof(response);
    if (!bmiExchange(&command, sizeof(command), &response, responseLength))
        return false;
    _fwPostTargetVersion = response.version;
    _fwPostTargetType = response.type;
    _fwPostBMIProbeSucceeded = responseLength == sizeof(response) && response.length == sizeof(response) && response.version == _bmiTargetVersion && response.type == _bmiTargetType;
    if (!_fwPostBMIProbeSucceeded)
        return false;

    _fwStatus = "readback-failed";
    _fwReadbackInProgress = true;
    const bool readbackOK = verifyFirmwareSegments();
    _fwReadbackInProgress = false;
    if (!readbackOK)
        return false;
    _fwStatus = "download-verified-before-reset";
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "Ath10kMac: WLAN DOWNLOAD VERIFIED image=%u segment-data=%u segments=%u entry=0x%08x; BMI_DONE not sent\n",
                      payload().kFirmwareSize, _fwReadbackBytes, _fwVerifiedSegments,
                      payload().kFirmwareEntryAddress);
    return true;
}

