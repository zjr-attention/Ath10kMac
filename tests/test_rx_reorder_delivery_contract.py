import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RX = (ROOT / "src/kext/Ath10kRX.hpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
NETWORK = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()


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


class RXReorderDeliveryContractTests(unittest.TestCase):
    def test_reorder_is_entered_only_after_dma_and_software_ownership_commit(self):
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        ownership = service.index("s.pendingMPDUs -= metadataConsumed")
        defrag = service.index("_rxDefrag.commitTransaction(_connection)")
        batch = service.index("_rxBatch.commitDiagnostics(_connection)")
        finish = service.index("finishNetworkRX()")
        self.assertLess(ownership, defrag)
        self.assertLess(defrag, batch)
        self.assertLess(batch, finish)

    def test_reorder_clone_failure_is_a_consumed_completion_drop_not_retry(self):
        receive = body(RX, "void receive(ConnectionState &s, RXBatch &b, UInt64 now")
        self.assertIn("RXBatch *copy = clone(b)", receive)
        clone_failure = receive.index("if (!copy)")
        self.assertIn("rxDrop(s, ConnectionState::Allocation)", receive[clone_failure:])
        self.assertNotIn("return false", receive[clone_failure:])
        self.assertNotIn("b.transactional", receive)

    def test_secure_reorder_defers_pn_acceptance_until_ordered_release(self):
        receive = body(RX, "void receive(ConnectionState &s, RXBatch &b, UInt64 now")
        secure_branch = receive.index("if (!s.secure)")
        seq_update = receive.index("last = b.sequence")
        self.assertLess(secure_branch, seq_update)
        self.assertIn("if (!s.secure)", receive[:seq_update])
        release = body(NETWORK, "void Ath10kPCIDevice::releaseRXBatch(")
        self.assertIn("b.rxKeyEpoch != s.rxKeyEpoch", release)
        self.assertEqual(release.count("acceptSecureRX("), 1)
        accepted = release.index("acceptSecureRX(")
        delivery_loop = release.index("for (UInt32 i = 0; i < b.count; ++i)", accepted)
        self.assertLess(accepted, delivery_loop)

    def test_key_epoch_is_captured_once_and_checked_before_release(self):
        append = body(RX, "inline bool appendRXBatch(")
        self.assertIn("b.rxKeyEpoch = s.rxKeyEpoch", append)
        release = body(NETWORK, "void Ath10kPCIDevice::releaseRXBatch(")
        epoch_check = release.index("b.rxKeyEpoch != s.rxKeyEpoch")
        secure_accept = release.index("acceptSecureRX(")
        self.assertLess(epoch_check, secure_accept)

    def test_packet_and_eapol_side_effects_are_downstream_of_secure_acceptance(self):
        release = body(NETWORK, "void Ath10kPCIDevice::releaseRXBatch(")
        accepted = release.index("if (!Ath10k::acceptSecureRX(")
        eapol_queue = release.index("bcopy(frame, s.eapolFrames")
        packet_alloc = release.index("mbuf_t packet = takeRXPacket(length)")
        self.assertLess(accepted, eapol_queue)
        self.assertLess(accepted, packet_alloc)

    def test_reorder_queue_is_bounded_and_clone_failure_does_not_publish_slot(self):
        self.assertIn("kReorderBudgetBytes = 1u << 20", RX)
        self.assertIn("kReorderMaxHeld = kReorderBudgetBytes / (kRXBatchBytes + 512)", RX)
        receive = body(RX, "void receive(ConnectionState &s, RXBatch &b, UInt64 now")
        clone = receive.index("RXBatch *copy = clone(b)")
        slot = receive.index("q.slots[b.sequence & 63] = copy")
        self.assertLess(clone, slot)
        self.assertIn("if (!copy)", receive[clone:slot])


if __name__ == "__main__":
    unittest.main()
