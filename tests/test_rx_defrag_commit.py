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
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


class RXDefragCommitTests(unittest.TestCase):
    def test_defrag_has_explicit_begin_commit_cancel_boundary(self):
        self.assertIn("void beginTransaction()", RX)
        self.assertIn("void cancelTransaction()", RX)
        self.assertIn("void commitTransaction(ConnectionState &s)", RX)
        commit = body(RX, "void commitTransaction(ConnectionState &s)")
        self.assertIn("entries[pendingTID] = pendingEntry", commit)
        self.assertIn("completed += pendingCompleted", commit)
        self.assertIn("rxDrop(s, ConnectionState::Fragment)", commit)

    def test_transactional_receive_uses_private_entry_and_counter_deltas(self):
        receive = body(RX, "int receive(ConnectionState &s,")
        self.assertIn("pendingEntry = entries[tid]", receive)
        self.assertIn("auto &e = transactionActive ? pendingEntry : entries[tid]", receive)
        for marker in ("pendingRejected", "pendingTimeouts", "pendingDuplicates", "pendingWaiting", "pendingCompleted", "pendingDrops"):
            self.assertIn(marker, receive)

    def test_ht_rx_starts_defrag_transaction_before_delivery(self):
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        begin = service.index("_rxDefrag.beginTransaction()")
        deliver = service.index("deliverNetworkRX(")
        self.assertLess(begin, deliver)
        self.assertLess(service.index('return "htt-paddr-pending-underflow"'), begin)

    def test_all_refill_failures_cancel_defrag_transaction(self):
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        for failure in (
            'return "htt-rx-buffer-sync"',
            'return "htt-refill-allocation"',
            'return "htt-refill-address"',
            'return "htt-refill-buffer-sync"',
            'return "htt-refill-ring-sync"',
            'return "htt-refill-index-sync"',
        ):
            begin = service.index("_rxDefrag.beginTransaction()")
            position = service.index(failure, begin)
            prefix = service[:position]
            self.assertGreater(prefix.rfind("_rxDefrag.cancelTransaction()"), begin, failure)

    def test_defrag_commit_precedes_network_batch_finish_after_ring_ownership(self):
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        self.assertLess(service.index("s.statusRead ="), service.index("_rxDefrag.commitTransaction(_connection)"))
        self.assertLess(service.index("_rxDefrag.commitTransaction(_connection)"), service.index("finishNetworkRX()"))

    def test_network_rx_uses_device_defrag_transaction(self):
        deliver = body(NETWORK, "void Ath10kPCIDevice::deliverNetworkRX(")
        self.assertIn("_rxDefrag.receive(", deliver)
        self.assertNotIn("commitTransaction", deliver)
        self.assertNotIn("cancelTransaction", deliver)


if __name__ == "__main__":
    unittest.main()
