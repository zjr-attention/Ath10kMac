import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class HTTRuntimeDiagnosticsTests(unittest.TestCase):
    def test_runtime_receive_records_ce_endpoint_and_htt_dispatch(self):
        source = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        for token in (
            "Ath10kWMIRuntimeLastEndpointCE1",
            "Ath10kWMIRuntimeLastEndpointCE2",
            "Ath10kWMIRuntimeLastPayloadByteCE1",
            "Ath10kWMIRuntimeLastPayloadByteCE2",
            "Ath10kHTTRuntimeFrames",
            "Ath10kHTTRuntimeRejected",
            "Ath10kHTTRuntimeFramesCE1",
            "Ath10kHTTRuntimeFramesCE2",
            "Ath10kHTTRuntimeRejectedCE1",
            "Ath10kHTTRuntimeRejectedCE2",
            "Ath10kHTTRuntimeLastCE",
            "Ath10kHTTRuntimeLastEndpoint",
            "Ath10kHTTRuntimeLastBytes",
            "Ath10kHTTRuntimeLastPayloadBytes",
            "Ath10kHTTRuntimeLastReject",
            "recordHTTRuntimeFrame(_wmiLive, ce, raw[0], bytes",
        ):
            self.assertIn(token, source)

    def test_pool_sample_records_done_descriptor_and_ring_snapshot(self):
        source = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        for token in (
            "Ath10kHTTRxDoneFirstBuffer",
            "Ath10kHTTRxDoneFirstAttention",
            "Ath10kHTTRxDoneFirstInfo",
            "Ath10kHTTRxDoneLastInfo",
            "Ath10kHTTRxDoneScanLastBuffer",
            "Ath10kHTTRxDoneScanLastAttention",
            "Ath10kHTTRxRingHostWriteIndex",
            "Ath10kHTTRxRingFirstAddress",
            "Ath10kHTTRxRingLastAddress",
        ):
            self.assertIn(token, source)
        self.assertIn("const UInt32 info = Ath10k::wmiReadLE32(data + 12)", source)
        self.assertIn("_rxSetup.ringHostWriteIndex = Ath10k::wmiReadLE32", source)

    def test_done_scan_does_not_overwrite_completion_not_ready_evidence(self):
        source = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        sample = source.split("const char *Ath10kPCIDevice::sampleHTTRxPool()", 1)[1]
        sample = sample.split("const char *Ath10kPCIDevice::serviceWMIVdevCreate", 1)[0]
        self.assertNotIn("rxDoneLastBuffer = i", sample)
        self.assertNotIn("rxDoneLastAttention = attention", sample)


if __name__ == "__main__":
    unittest.main()
