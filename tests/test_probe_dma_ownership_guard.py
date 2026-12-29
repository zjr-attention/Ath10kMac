from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPP = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
HPP = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()


def _function_body(source: str, signature: str) -> str:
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
    raise AssertionError(f"unterminated function: {signature}")


def test_probe_state_clear_refuses_unquiesced_dma_ownership():
    body = _function_body(CPP, "bool Ath10kPCIDevice::clearTargetProbeState()")
    guard = body.index("if (_runtimeActive")
    first_dma_release = body.index("for (auto &buffer : _httRecycled)")
    assert guard < first_dma_release
    for token in (
        "_runtimeActive", "_runtimeCE1Armed", "_runtimeInterruptsEnabled",
        "_wmiLive.active", "_rxSetup.txOwned", "_rxSetup.ringOwned",
        "_cePipesProgrammed", "_ceDiagTransferUncertain",
        "_bmiTransferUncertain", "_dmaQuarantine",
    ):
        assert token in body[guard:first_dma_release]
    assert "return false;" in body[guard:first_dma_release]


def test_probe_aborts_when_dma_ownership_guard_fails():
    body = _function_body(CPP, "bool Ath10kPCIDevice::probeTarget()")
    assert "if (!clearTargetProbeState())" in body
    assert body.index("if (!clearTargetProbeState())") < body.index("_targetProbeAttempted = true")
    assert "bool clearTargetProbeState();" in HPP
