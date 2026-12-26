from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CE = (ROOT / "src/kext/Ath10kCE.hpp").read_text()
CONNECTION = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
RX_SETUP = (ROOT / "src/kext/Ath10kRxSetup.hpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
HTC_METHODS = (ROOT / "tests/htc_methods.inc").read_text()
AUDIT = (ROOT / "docs/R08-J-SECURITY-INDICATION-CE-ORDER-AUDIT.md").read_text()


def function_body(source: str, signature: str, next_signature: str) -> str:
    start = source.index(signature)
    end = source.index(next_signature, start)
    return source[start:end]


def test_ce_table_keeps_htt_and_wmi_receive_paths_separate():
    assert '"HTT+HTC T2H"' in CE
    assert '"WMI T2H"' in CE
    assert '"WMI H2T"' in CE
    assert '"HTT H2T"' in CE
    assert "{ 0, 2048, 512" in CE
    assert "{ 0, 2048, 128" in CE


def test_security_install_is_wmi_command_on_ce3():
    build = function_body(CONNECTION, "inline UInt32 buildSecurityWMI", "inline UInt32 buildStationManagement")
    worker = function_body(HTC_METHODS, "const char *Ath10kPCIDevice::serviceConnection(UInt64", "const char *Ath10kPCIDevice::serviceAPMaintenance")
    assert "cmd = 0x5009" in build
    assert "submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext)" in worker


def test_sec_ind_is_parsed_on_htt_control_receive_path():
    validator = function_body(CONNECTION, "inline const char *validateConnectionHTT", "inline void clearPeerBA")
    parser = RX_SETUP[RX_SETUP.index("inline const char *parseHTTSetup"):RX_SETUP.rindex("} // namespace Ath10k")]
    assert "case 0xb:" in validator
    assert "commitConnectionHTT(*connection, f, observedNS)" in parser
    assert "const bool isHTT = _htcHTTData.connected && raw[0] == _htcHTTData.endpoint" in DEVICE


def test_runtime_drains_independent_ce_rings_in_fixed_host_poll_order():
    drain = function_body(DEVICE, "const char *Ath10kPCIDevice::drainWMIRuntime", "bool Ath10kPCIDevice::preparePCIeBringupParity")
    runtime = function_body(DEVICE, "const char *Ath10kPCIDevice::serviceRuntime", "void Ath10kPCIDevice::wmiTimerFired")
    assert "for (UInt32 ce = 1; ce <= 2" in drain
    assert "ce == 1 ? _runtimeRxSlot : _wmi.slot" in drain
    assert "auto &buffer = ce == 1 ? _htcReadyBuffer : _wmiRxBuffer" in drain
    assert runtime.index("drainWMIRuntime()") < runtime.index("serviceConnection(")


def test_no_host_cross_ce_sequence_or_htt_flush_is_claimed():
    assert "sequence number" in AUDIT
    assert "firmware queue-empty acknowledgement for CE1" in AUDIT
    assert "does not establish a total order across them" in AUDIT
    assert "queue flush" in AUDIT


def test_phase_four_echo_is_after_key_install_not_a_preinstall_fence():
    worker = function_body(HTC_METHODS, "const char *Ath10kPCIDevice::serviceConnection(UInt64", "const char *Ath10kPCIDevice::serviceAPMaintenance")
    phase_four = worker.index("if (s.securityPhase == 4)")
    submit = worker.index("submitNetworkCE(3, _connectionCommand, bytes, s.wmiNext)", phase_four)
    wait_echo = worker.index("if (s.securityPhase == 4 && (!_connectionEcho.replyReceived", submit)
    assert phase_four < submit < wait_echo
    assert "post-install phase-4 Echo" in AUDIT
