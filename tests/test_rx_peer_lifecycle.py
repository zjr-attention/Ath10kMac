import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
RX = (ROOT / "src/kext/Ath10kRX.hpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()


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


class RXPeerLifecycleTests(unittest.TestCase):
    def test_peer_unmap_and_remap_advance_only_the_named_peer_epoch(self):
        clear = body(CONNECTION, "inline void clearPeerBA(")
        self.assertNotIn("peerIdentityGeneration", clear)
        self.assertIn("UInt32 peerIdentityGenerations[2048]", CONNECTION)
        commit = body(CONNECTION, "inline void commitConnectionHTT(")
        self.assertIn("advancePeerIdentityGeneration(s, htcReadLE16(f + 10));", commit)

    def test_defrag_invalidates_only_the_entry_for_the_changed_peer_and_tid(self):
        defrag = RX[RX.index("struct RXDefrag") : RX.index("struct RXReorder")]
        invalidate = body(defrag, "static void invalidateStalePeerEntry(")
        self.assertIn("entry.peer != peer", invalidate)
        self.assertIn("entry.peerGeneration != generation", invalidate)
        self.assertIn("invalidateStalePeerEntry(e, peer, currentPeerGeneration);", defrag)
        sync = body(defrag, "void syncPeerIdentityGenerations(")
        self.assertIn("entry.peerGeneration != peerIdentityGeneration(s, entry.peer)", sync)
        self.assertIn("_rxDefrag.syncPeerIdentityGenerations(_connection);", DEVICE)
        self.assertNotIn("_rxDefragPeerGeneration", DEVICE)

    def test_rx_worker_wipes_only_entries_for_changed_peer(self):
        service = body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRx()")
        self.assertLess(service.index("syncPeerIdentityGenerations"), service.index("auto &s = _rxSetup"))
        self.assertNotIn("syncPeerIdentityGeneration(", service)

    def test_peer_identity_generation_is_distinct_from_ba_generation(self):
        self.assertIn("UInt32 generation = 0;", CONNECTION)
        self.assertIn("UInt32 peerIdentityGeneration = 0", CONNECTION)
        self.assertIn("++ba.generation", body(CONNECTION, "inline void clearPeerBA("))

    def test_both_peer_remap_and_unmap_invalidate_ba_and_fragment_identity(self):
        commit = body(CONNECTION, "inline void commitConnectionHTT(")
        self.assertIn("clearPeerBA(s, id);", commit)
        self.assertGreaterEqual(commit.count("clearPeerBA(s, id);"), 2)

    def test_runtime_drains_control_events_before_rx_completion_service(self):
        runtime = body(DEVICE, "const char *Ath10kPCIDevice::serviceRuntime()")
        self.assertLess(runtime.index("drainWMIRuntime()"), runtime.index("serviceHTTRx()"))


if __name__ == "__main__":
    unittest.main()
