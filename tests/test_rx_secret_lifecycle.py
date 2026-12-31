import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RX = (ROOT / "src/kext/Ath10kRX.hpp").read_text()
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


class RXSecretLifecycleTests(unittest.TestCase):
    def test_defrag_transaction_cancel_and_reset_wipe_pending_plaintext(self):
        cancel = body(RX, "void cancelTransaction()")
        defrag = RX[RX.index("struct RXDefrag") : RX.index("struct RXReorder")]
        begin = body(defrag, "void beginTransaction()")
        reset = body(defrag, "void reset()")
        self.assertIn("clearEntry(pendingEntry)", begin)
        self.assertIn("clearEntry(pendingEntry)", cancel)
        self.assertIn("clearEntry(e)", reset)

    def test_defrag_expiry_and_rejection_paths_clear_entry_contents(self):
        poll = body(RX, "void poll(UInt64 now)")
        receive = body(RX, "int receive(ConnectionState &s, const UInt8 *d")
        self.assertIn("clearEntry(e)", poll)
        self.assertIn("clearEntry(e)", receive)
        self.assertNotIn("e.active = false", receive)

    def test_rx_batch_scratch_wipe_clears_only_live_payload_and_descriptor(self):
        wipe = body(RX, "void wipe()")
        self.assertIn("AthSecurity::wipe(data, used)", wipe)
        self.assertIn("AthSecurity::wipe(descriptor", wipe)

    def test_rx_service_aborts_and_success_clear_staged_payload(self):
        service = body((ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text(),
                       "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        self.assertIn("auto abortRXStage", service)
        self.assertIn("_rxBatch.wipe()", service)
        self.assertIn("AthSecurity::wipe(_rxAssembly, assemblyBytesUsed)", service)
        self.assertLess(service.index("finishNetworkRX()"), service.rindex("_rxBatch.wipe()"))

    def test_reorder_batches_are_wiped_before_destroy(self):
        step = body(RX, "void step(Session &q, bool discard")
        clear = body(RX, "void clear(Session &q, bool discard")
        # 紧凑条目是变长分配：擦除范围是 allocBytes，并把该长度交给 destroy。
        self.assertIn("const UInt32 bytes = e->allocBytes", step)
        self.assertLess(step.index("AthSecurity::wipe(e, bytes)"), step.index("destroy(e, bytes)"))
        self.assertLess(clear.index("AthSecurity::wipe(e, bytes)"), clear.index("destroy(e, bytes)"))

    def test_peer_unmap_discards_reorder_queue_but_delba_drains(self):
        clear_peer = body((ROOT / "src/kext/Ath10kConnection.hpp").read_text(), "inline void clearPeerBA(")
        poll = body(RX, "void poll(ConnectionState &s, UInt64 now")
        addba = body((ROOT / "src/kext/Ath10kConnection.hpp").read_text(), "inline void commitConnectionHTT(")
        self.assertIn("ba.discardPending = true", clear_peer)
        self.assertIn("match->discardPending = false", addba)
        self.assertIn("s.ba[i].discardPending", poll)
        self.assertIn("clear(q, true", poll)
        self.assertIn("// DELBA: drain in sequence order", poll)

    def test_rekey_and_link_down_discard_old_queued_frames(self):
        self.assertIn("_rxReorder.discardForKeyChange", NETWORK)
        self.assertIn("_rxDefrag.reset()", NETWORK)
        link = body(NETWORK, "void Ath10kPCIDevice::networkLink(bool up)")
        self.assertIn("_rxReorder.reset", link)
        self.assertIn("_rxDefrag.reset", link)


if __name__ == "__main__":
    unittest.main()
