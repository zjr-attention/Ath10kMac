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
        self.assertIn("RXReorderEntry *copy = clone(b)", receive)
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
        release = body(NETWORK, "void Ath10kPCIDevice::releaseRXFrames(")
        self.assertIn("f.rxKeyEpoch != s.rxKeyEpoch", release)
        self.assertEqual(release.count("acceptSecureRX("), 1)
        accepted = release.index("acceptSecureRX(")
        delivery_loop = release.index("for (UInt32 i = 0; i < f.count; ++i)", accepted)
        self.assertLess(accepted, delivery_loop)

    def test_key_epoch_is_captured_once_and_checked_before_release(self):
        append = body(RX, "inline bool appendRXBatch(")
        self.assertIn("b.rxKeyEpoch = s.rxKeyEpoch", append)
        release = body(NETWORK, "void Ath10kPCIDevice::releaseRXFrames(")
        epoch_check = release.index("f.rxKeyEpoch != s.rxKeyEpoch")
        secure_accept = release.index("acceptSecureRX(")
        self.assertLess(epoch_check, secure_accept)

    def test_packet_and_eapol_side_effects_are_downstream_of_secure_acceptance(self):
        release = body(NETWORK, "void Ath10kPCIDevice::releaseRXFrames(")
        accepted = release.index("if (!Ath10k::acceptSecureRX(")
        eapol_queue = release.index("bcopy(frame, s.eapolFrames")
        packet_alloc = release.index("mbuf_t packet = takeRXPacket(length)")
        self.assertLess(accepted, eapol_queue)
        self.assertLess(accepted, packet_alloc)

    def test_reorder_queue_is_bounded_and_clone_failure_does_not_publish_slot(self):
        self.assertIn("kReorderBudgetBytes = 1u << 20", RX)
        self.assertIn("kReorderSessionBudgetBytes = kReorderBudgetBytes / 4", RX)
        receive = body(RX, "void receive(ConnectionState &s, RXBatch &b, UInt64 now")
        clone = receive.index("RXReorderEntry *copy = clone(b)")
        slot = receive.index("q.slots[b.sequence & 63] = copy")
        self.assertLess(clone, slot)
        self.assertIn("if (!copy)", receive[clone:slot])

    def test_reorder_storage_is_compact_and_billed_by_actual_payload(self):
        # 重新排序不再复制固定尺寸 RXBatch：条目按 count/used 变长分配。
        self.assertIn("static_cast<UInt32>(sizeof(RXReorderEntry)) + 4u * count + used", RX)
        pack = body(RX, "inline bool rxReorderPack(")
        self.assertIn("e.allocBytes = rxReorderEntryBytes(b.count, b.used)", pack)
        self.assertIn("for (UInt32 i = 0; i < b.used; ++i)", pack)
        receive = body(RX, "void receive(ConnectionState &s, RXBatch &b, UInt64 now")
        global_check = receive.index("heldBytes + cost > kReorderBudgetBytes")
        session_check = receive.index("q.bytes + cost > kReorderSessionBudgetBytes")
        self.assertLess(global_check, session_check)
        self.assertNotIn("sizeof(RXBatch)", NETWORK)
        self.assertIn("AthSecurity::wipe(e, bytes)", body(RX, "void step(Session &q, bool discard"))


if __name__ == "__main__":
    unittest.main()
