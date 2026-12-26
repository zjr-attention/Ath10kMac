from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
SECURITY_TEST = (ROOT / "tests/test_security_disconnect.cpp").read_text()
AUDIT = (ROOT / "docs/R08-I-SECURITY-INDICATION-EPOCH-AUDIT.md").read_text()


def test_sec_ind_wire_validator_has_no_generation_or_command_token():
    validator = CONNECTION[CONNECTION.index("inline const char *validateConnectionHTT"):CONNECTION.index("inline void clearPeerBA")]
    sec_case = validator[validator.index("case 0xb:"):validator.index("case 7:")]
    assert "securityGeneration" not in sec_case
    assert "rxKeyEpoch" not in sec_case
    assert "peerId" in sec_case or "mappedPeer" in sec_case


def test_sec_ind_ack_is_phase_cipher_and_peer_bound_but_not_command_bound():
    commit = CONNECTION[CONNECTION.index("inline void commitConnectionHTT"):]
    sec_case = commit[commit.index("if (f[8] == 0xb)"):commit.index("if (f[8] == 5 || f[8] == 6)")]
    assert "s.securityAck = d.ack = true" in sec_case
    assert "securityGeneration" not in sec_case
    assert "rxKeyEpoch" not in sec_case


def test_known_same_peer_stale_ack_ambiguity_is_explicitly_tested():
    assert "Known protocol limitation" in SECURITY_TEST
    assert "delayed old 0x86 indication" in SECURITY_TEST
    assert "NOT evidence that stale acknowledgements are safe" in SECURITY_TEST
    assert "same mapped peer" in AUDIT


def test_peer_map_unmap_count_regressions_are_covered():
    assert "Duplicate MAP and unknown UNMAP" in SECURITY_TEST
    assert "peers.peerCount == 1" in SECURITY_TEST
    assert "peers.diagnostics.unknownUnmaps == 1" in SECURITY_TEST


def test_local_command_tracker_is_phase_binding_not_wire_generation():
    assert "securityCommandInFlight" in CONNECTION
    assert "securityCommandPhase" in CONNECTION
    assert "securityCommandSerial" in CONNECTION
    validator = CONNECTION[CONNECTION.index("inline const char *validateConnectionHTT"):CONNECTION.index("inline void clearPeerBA")]
    sec_case = validator[validator.index("case 0xb:"):validator.index("case 7:")]
    assert "securityCommandPhase != s.securityPhase" in sec_case
    assert "securityCommandSerial" not in sec_case
