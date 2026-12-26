from pathlib import Path
import importlib.util

ROOT = Path(__file__).resolve().parents[1]
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
RX_SETUP = (ROOT / "src/kext/Ath10kRxSetup.hpp").read_text()
NETWORK = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
METHODS = (ROOT / "tests/htc_methods.inc").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
SCRIPT = ROOT / "scripts/capture-security.py"


def body(source: str, start: str, end: str) -> str:
    return source[source.index(start):source.index(end, source.index(start))]


def test_trace_contains_only_protocol_metadata_and_monotonic_times():
    fields = body(CONNECTION, "struct SecurityCommandDiagnostics", "} securityCommandDiagnostics")
    assert "lastSubmitNS" in fields and "lastCE3CompleteNS" in fields and "lastSECIndicationNS" in fields
    assert "lastPhase4EchoNS" in fields and "phase4EchoLatencyNS" in fields
    assert "lastAcceptedSECIndicationNS" in fields
    assert "acceptedIndications" in fields and "duplicateIndications" in fields
    assert "key bytes" in CONNECTION
    assert "UInt8 temporalKey" not in fields and "UInt64 pairPN" not in fields


def test_submit_timestamp_is_recorded_only_after_successful_ce3_submission():
    worker = body(METHODS, "const char *Ath10kPCIDevice::serviceConnection(UInt64", "const char *Ath10kPCIDevice::serviceAPMaintenance")
    submit = worker.index("const char *error = submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext)")
    success = worker.index("securityTrace.lastSubmitNS = Ath10k::uptimeNS()", submit)
    assert worker.index("if (error)", submit) < success
    assert "securityTrace.lastResult = \"submit-error\"" in worker


def test_ce3_completion_and_sec_indication_have_separate_timestamps():
    worker = body(METHODS, "const char *Ath10kPCIDevice::serviceConnection(UInt64", "const char *Ath10kPCIDevice::serviceAPMaintenance")
    assert "recordSecurityCommandCE3Completion(s, Ath10k::uptimeNS())" in worker
    commit = body(CONNECTION, "inline void commitConnectionHTT(", "inline UInt8 txAccessCategory(")
    assert "trace.lastSECIndicationNS = observedNS" in commit
    assert "trace.submitToSECIndNS = observedNS - trace.lastSubmitNS" in commit


def test_htt_parser_receives_host_monotonic_timestamp():
    assert "UInt64 observedNS = 0" in RX_SETUP
    assert "commitConnectionHTT(*connection, f, observedNS)" in RX_SETUP
    assert "&_connection, Ath10k::uptimeNS())" in DEVICE


def test_diagnostics_are_published_without_key_or_replay_material():
    for key in ("Ath10kSecurityCommandLastSubmitNS", "Ath10kSecurityCommandLastCE3CompleteNS",
                "Ath10kSecurityCommandLastSECIndicationNS", "Ath10kSecurityCommandLastAcceptedSECIndicationNS",
                "Ath10kSecurityCommandLastPhase4EchoNS",
                "Ath10kSecurityCommandPhase4EchoLatencyNS", "Ath10kSecurityCommandInFlight",
                "Ath10kSecurityCommandActivePhase", "Ath10kSecurityCommandSubmitToCE3NS",
                "Ath10kSecurityCommandSubmitToSECIndNS", "Ath10kSecurityCommandCE3ToSECIndNS",
                "Ath10kSecurityCommandSecurityGeneration", "Ath10kSecurityCommandRXKeyEpoch",
                "Ath10kSecurityCommandPeerIdentityGeneration", "Ath10kSecurityCommandLastResult"):
        assert key in NETWORK
    assert "Ath10kSecurityCommandKey" not in NETWORK
    assert "Ath10kSecurityCommandPN" not in NETWORK


def test_capture_allowlist_excludes_secrets_and_tracks_counter_deltas():
    source = SCRIPT.read_text()
    assert "Ath10kSecurityCommandAcceptedSECIndications" in source
    assert "delta_since_previous" in source and "counter_delta_status" in source
    assert "capture_id" in source and "uuid.uuid4" in source
    assert "decrease-wrap-or-reset-ambiguous" in source
    assert "separate clock domains" in source
    assert "temporalKey" not in source and "pairPN" not in source and "MIC" in source
    spec = importlib.util.spec_from_file_location("capture_security", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(module)
    parsed = module.parse_ioreg('"Ath10kSecurityCommandSubmitted" = 4\n"Ath10kSecurityCommandLastResult" = "ce3-complete"\n"Ath10kSecurityCommandSerial" = 9')
    assert parsed["Ath10kSecurityCommandSubmitted"] == 4
    assert parsed["Ath10kSecurityCommandLastResult"] == "ce3-complete"
    assert "Ath10kSecurityCommandSerial" in parsed
    assert "Ath10kSecurityCommandLastPhase4EchoNS" not in parsed
    assert "Ath10kSecurityCommandKeyBytes" not in module.FIELDS
    assert "Ath10kSecurityCommandPN" not in module.FIELDS
    assert module.counter_delta(4, 7) == (3, "nondecreasing-candidate")
    assert module.counter_delta(7, 7) == (0, "unchanged-snapshot")
    assert module.counter_delta(0xFFFFFFFE, 2) == (None, "decrease-wrap-or-reset-ambiguous")
    assert module.counter_delta(True, 2) == (None, "missing-or-invalid")
