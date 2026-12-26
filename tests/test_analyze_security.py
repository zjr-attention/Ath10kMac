import importlib.util
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "analyze-security.py"
spec = importlib.util.spec_from_file_location("analyze_security", SCRIPT)
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

def rec(serial, submitted=1, ce3=1, sec=1, accepted=1, peer=7, phase=2,
        submit_ns=100, ce3_ns=200, sec_ns=250, echo_ns=None, sample=1,
        capture_id="capture-A", host_mono=1_000):
    values = {
        "Ath10kSecurityCommandSerial": serial,
        "Ath10kSecurityCommandSubmitted": submitted,
        "Ath10kSecurityCommandCE3Completions": ce3,
        "Ath10kSecurityCommandSECIndications": sec,
        "Ath10kSecurityCommandAcceptedSECIndications": accepted,
        "Ath10kSecurityCommandPeer": peer,
        "Ath10kSecurityCommandPhase": phase,
        "Ath10kSecurityCommandLastSubmitNS": submit_ns,
        "Ath10kSecurityCommandLastCE3CompleteNS": ce3_ns,
        "Ath10kSecurityCommandLastAcceptedSECIndicationNS": sec_ns,
    }
    if echo_ns is not None:
        values["Ath10kSecurityCommandLastPhase4EchoNS"] = echo_ns
    return {"capture_id": capture_id, "sample": sample,
            "host_monotonic_ns": host_mono, "driver_clock": "uptimeNS", "values": values}



class TestAnalyzeSecurity(unittest.TestCase):
    def test_groups_by_host_serial_and_computes_host_observation_delta(self):
        r = mod.analyze([rec(4)])
        tx = r["transactions"][0]
        assert tx["derived"]["hostSubmitToCE3NS"] == 100
        assert tx["derived"]["hostCE3ToAcceptedSECIndNS"] == 50

    def test_counter_decrease_is_ambiguous_not_wrapped_automatically(self):
        a, b = rec(3, submitted=9), rec(3, submitted=2)
        tx = mod.analyze([a,b])["transactions"][0]
        d = tx["counterDeltas"]["submitted"][0]
        assert d["status"] == "decrease-wrap-or-reset-ambiguous"
        assert d["delta"] is None

    def test_nondecreasing_counter_delta_is_only_candidate(self):
        tx = mod.analyze([rec(2, submitted=4), rec(2, submitted=7)])["transactions"][0]
        d = tx["counterDeltas"]["submitted"][0]
        assert d["status"] == "candidate-nondecreasing-delta" and d["delta"] == 3

    def test_peer_or_epoch_change_inside_host_serial_is_flagged(self):
        a, b = rec(8), rec(8, peer=9)
        tx = mod.analyze([a,b])["transactions"][0]
        assert any(x["code"] == "context-changed-within-serial" for x in tx["findings"])

    def test_phase4_echo_is_not_misrepresented_as_barrier(self):
        tx = mod.analyze([rec(9, echo_ns=300)])["transactions"][0]
        assert any(x["code"] == "echo-not-a-ce1-barrier" for x in tx["findings"])

    def test_missing_serial_is_not_grouped(self):
        tx = mod.analyze([{"Ath10kSecurityCommandSubmitted": 1}])
        assert tx["transactionCount"] == 0

    def test_boolean_is_not_accepted_as_numeric_counter(self):
        tx = mod.analyze([rec(1, submitted=True)])["transactions"][0]
        assert "submitted" not in tx["counters"]


    def test_capture_envelope_is_flattened_and_keeps_capture_metadata(self):
        tx = mod.analyze([rec(14)])
        assert tx["schema"] == "ath10kmac-r08n-security-analysis-v2"
        assert tx["transactions"][0]["captureId"] == "capture-A"
        assert tx["transactions"][0]["derived"]["hostSubmitToCE3NS"] == 100

    def test_reused_serial_in_different_capture_sessions_is_not_merged(self):
        a = rec(5, capture_id="capture-A", sample=1, host_mono=100)
        b = rec(5, capture_id="capture-B", sample=1, host_mono=200)
        result = mod.analyze([a, b])
        assert result["transactionCount"] == 2

    def test_monotonic_reset_splits_legacy_capture_stream(self):
        a = rec(6, capture_id=None, sample=1, host_mono=900)
        b = rec(6, capture_id=None, sample=2, host_mono=10)
        result = mod.analyze([a, b])
        assert result["captureEpochCount"] == 2
        assert result["transactionCount"] == 2

    def test_legacy_flat_records_do_not_claim_timestamp_epoch(self):
        flat = {"Ath10kSecurityCommandSerial": 7,
                "Ath10kSecurityCommandLastSubmitNS": 100,
                "Ath10kSecurityCommandLastCE3CompleteNS": 200}
        tx = mod.analyze([flat])["transactions"][0]
        assert "hostSubmitToCE3NS" not in tx.get("derived", {})
        assert any(f["code"] == "timestamp-epoch-unverified" for f in tx["findings"])

    def test_monotonic_reset_splits_even_when_capture_id_is_repeated(self):
        a = rec(11, capture_id="capture-same", sample=1, host_mono=500)
        b = rec(11, capture_id="capture-same", sample=2, host_mono=5)
        result = mod.analyze([a, b])
        assert result["captureEpochCount"] == 2
        assert result["transactionCount"] == 2
