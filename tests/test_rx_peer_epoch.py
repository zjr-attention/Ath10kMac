from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SETUP = (ROOT / "src/kext/Ath10kRxSetup.hpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
HEADER = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()


def test_all_rx_indication_formats_capture_the_indicated_peer_epoch():
    assert SETUP.count("peerIdentityGeneration(*connection, htcReadLE16(f + 10))") == 3


def test_service_copies_epoch_and_peer_for_each_logical_mpdu():
    assert "peerGenerations[logical] = s.mpduPeerGeneration[metadataSlot];" in DEVICE
    assert "peers[logical] = s.mpduPeer[metadataSlot];" in DEVICE
    assert "UInt32 peerGenerations[256] {};" in HEADER


def test_stale_peer_is_rejected_only_against_its_own_generation():
    stale = DEVICE.index("bool stalePeerIdentity = false;")
    compare = DEVICE.index("peerGenerations[n] != Ath10k::peerIdentityGeneration(_connection, peers[n])", stale)
    delivery_loop = DEVICE.index("for (UInt32 n = 0; !stalePeerIdentity && n < logical; ++n)", compare)
    deliver = DEVICE.index("deliverNetworkRX(", delivery_loop)
    assert stale < compare < delivery_loop < deliver
    assert "ConnectionState::Peer" in DEVICE[compare:delivery_loop]
    assert "peerIdentityGenerations[2048]" in CONNECTION


def test_peer_transitions_advance_only_the_named_peer_epoch():
    assert "advancePeerIdentityGeneration(s, htcReadLE16(f + 10));" in CONNECTION
    assert "UInt32 peerIdentityGeneration(const ConnectionState &s, UInt16 id)" in CONNECTION
    clear = CONNECTION[CONNECTION.index("inline void clearPeerBA("):CONNECTION.index("inline void recordSecurityCommandCE3Completion(")]
    assert "peerIdentityGeneration" not in clear


def test_stale_completion_still_recycles_dma_ownership():
    stale = DEVICE.index("bool stalePeerIdentity = false;")
    refill = DEVICE.index("if (!buffer.syncForDevice())", stale)
    commit = DEVICE.index("s.writeIndex = next;", refill)
    assert stale < refill < commit
    assert "_rxDefrag.commitTransaction(_connection);" in DEVICE[commit:]
