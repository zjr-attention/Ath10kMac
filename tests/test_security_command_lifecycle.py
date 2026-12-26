from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
NETWORK = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
USER = (ROOT / "src/control/Ath10kUserClient.cpp").read_text()
METHODS = (ROOT / "tests/htc_methods.inc").read_text()


def body(source: str, start: str, end: str) -> str:
    a = source.index(start)
    b = source.index(end, a)
    return source[a:b]


def test_install_indication_requires_an_outstanding_matching_local_phase():
    validator = body(CONNECTION, "inline const char *validateConnectionHTT", "inline void clearPeerBA")
    case = validator[validator.index("case 0xb:"):validator.index("case 7:")]
    assert "s.securityCommandInFlight" in case
    assert "s.securityCommandPhase != s.securityPhase" in case
    assert "s.submitted" in case


def test_key_command_tracker_is_armed_only_for_ptk_gtk_phases():
    worker = body(METHODS, "const char *Ath10kPCIDevice::serviceConnection(UInt64", "const char *Ath10kPCIDevice::serviceAPMaintenance")
    assert "if (s.securityPhase <= 2 && s.securityCommandInFlight)" in worker
    assert "s.securityCommandPhase = static_cast<UInt8>(s.securityPhase)" in worker
    assert "s.securityCommandInFlight = true" in worker
    assert "s.securityCommandInFlight = false" in worker


def test_phase_advance_requires_ce3_drain_and_sec_ind_ack():
    worker = body(METHODS, "const char *Ath10kPCIDevice::serviceConnection(UInt64", "const char *Ath10kPCIDevice::serviceAPMaintenance")
    drain = worker.index("if (s.wmiOwned)")
    ack = worker.index("if (!s.securityAck)", drain)
    clear = worker.index("s.securityCommandInFlight = false", ack)
    advance = worker.index("++s.securityPhase", clear)
    assert drain < ack < clear < advance


def test_rekey_admission_prevents_overlapping_pair_and_group_operations():
    rekey = body(USER, "if (r.operation == RekeyGroup || r.operation == RekeyPair)", "if (r.operation == InstallKeys)")
    assert "s.securityPhase != 5" in rekey
    assert "s.wmiOwned" in rekey
    assert "s.rekeyKind" in rekey
    assert "s.portAuthorized" in rekey


def test_initial_install_requires_verified_m3_and_empty_security_phase():
    install = body(USER, "if (r.operation == InstallKeys)", "if (r.operation == Authorize)")
    assert "s.securityPhase" in install
    assert "s.portAuthorized" in install
    assert "s.eapolDeliveredM3" in install
    assert "s.eapolM3Verified = true" in install


def test_host_command_serial_is_not_misrepresented_as_wire_correlation():
    fields = CONNECTION[CONNECTION.index("securityCommandSerial"):CONNECTION.index("signalDbm", CONNECTION.index("securityCommandSerial"))]
    validator = body(CONNECTION, "inline const char *validateConnectionHTT", "inline void clearPeerBA")
    case = validator[validator.index("case 0xb:"):validator.index("case 7:")]
    assert "securityCommandSerial" in fields
    assert "securityCommandSerial" not in case
    assert "securityGeneration" not in case
    assert "rxKeyEpoch" not in case
