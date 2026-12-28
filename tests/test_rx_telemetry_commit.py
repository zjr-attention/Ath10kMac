import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RX = (ROOT / "src/kext/Ath10kRX.hpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
NETWORK = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()


def body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:i]
    raise AssertionError(signature)


class RXTelemetryCommitTests(unittest.TestCase):
    def test_rx_batch_drop_counters_are_staged_until_commit(self):
        self.assertIn("bool failed = false, fragment = false, transactional = false", RX)
        self.assertIn("UInt32 stagedDrops[ConnectionState::DropCount]", RX)
        drop = body(RX, "inline void rxBatchDrop(")
        self.assertIn("if (b.transactional)", drop)
        self.assertIn("++b.stagedDrops[reason]", drop)
        self.assertIn("void commitDiagnostics(ConnectionState &s)", RX)
        append = body(RX, "inline bool appendRXBatch(")
        self.assertIn("rxBatchDrop(s, b, reason)", append)

    def test_rx_performance_and_drop_diagnostics_commit_after_ring_ownership(self):
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        ring = service.index("_httRxRing.syncForDevice()")
        index = service.index("_httRxIndex.syncForDevice()")
        ownership = service.index("s.pendingMPDUs -= metadataConsumed")
        diag = service.index("_rxBatch.commitDiagnostics(_connection)")
        performance = service.index("_perf.rxDirect += _rxServiceScratch.rxDirect")
        self.assertLess(ring, index)
        self.assertLess(index, ownership)
        self.assertLess(ownership, diag)
        self.assertLess(diag, performance)

    def test_decode_failure_registry_sample_is_deferred_to_completion_commit(self):
        deliver = body(NETWORK, "void Ath10kPCIDevice::deliverNetworkRX(")
        self.assertIn("++_rxServiceScratch.decodeFailures", deliver)
        self.assertNotIn("_rxDecodeSample", deliver)
        self.assertNotIn('"Ath10kDataRxDecodeFailures"', deliver)
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        self.assertIn("if (_rxServiceScratch.decodeFailures)", service)
        # 诊断属性只在 debug 构建发布，但提交边界不变。
        self.assertIn('ATH10K_DIAG_PROP("Ath10kDataRxDecodeFailures"', service)
        self.assertLess(service.index("s.pendingMPDUs -= metadataConsumed"), service.index("if (_rxServiceScratch.decodeFailures)"))


if __name__ == "__main__":
    unittest.main()
