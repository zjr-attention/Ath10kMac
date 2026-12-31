import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class P0RemediationContractTests(unittest.TestCase):
    def test_runtime_fault_taxonomy_is_explicit_and_fail_closed(self):
        src = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        start = src.index("inline const RuntimeFaultEntry *runtimeFaultTable(")
        end = src.index("inline RuntimeFaultClass classifyRuntimeFault(", start)
        table = src[start:end]
        self.assertIn('{ "htt-refill-allocation", RuntimeFaultClass::DeferredRetry }', table)
        self.assertIn('{ "htt-refill-buffer-sync", RuntimeFaultClass::Fatal }', table)
        self.assertIn('{ "htt-refill-ring-sync", RuntimeFaultClass::Fatal }', table)
        self.assertIn('{ "htt-refill-index-sync", RuntimeFaultClass::Fatal }', table)
        # 未登记的 reason 必须回落到 Fatal，而不是默认可重试。
        classify = src[src.index("inline RuntimeFaultClass classifyRuntimeFault("):]
        classify = classify[: classify.index("inline bool runtimeStateErrorRetryable(")]
        self.assertIn("return RuntimeFaultClass::Fatal;", classify)
        self.assertNotIn("sameText(reason,\n", classify)
        # 两个历史判定函数只能通过分级表派生，不能再各自维护列表。
        retry = src[src.index("inline bool runtimeStateErrorRetryable("):]
        retry = retry[: retry.index("inline bool associationLevelError(")]
        self.assertIn("classifyRuntimeFault(reason) == RuntimeFaultClass::DeferredRetry", retry)
        self.assertNotIn("sameText(reason,", retry)
        association = src[src.index("inline bool associationLevelError("):]
        association = association[: association.index("\n}") + 2]
        self.assertIn("RuntimeFaultClass::Association", association)
        self.assertNotIn("sameText(reason,", association)

    def test_stack_protector_defaults_on_with_an_explicit_opt_out(self):
        makefile = (ROOT / "Makefile").read_text()
        self.assertIn("STACK_PROTECTOR ?= 1", makefile)
        self.assertIn("STACK_PROTECTOR_FLAGS := -fstack-protector-strong", makefile)
        self.assertIn("STACK_PROTECTOR_SYMBOL_ARGS := --allow-kernel-canary", makefile)
        self.assertIn("check-kext-symbols.py $(STACK_PROTECTOR_SYMBOL_ARGS)", makefile)
        # STACK_PROTECTOR=0 still restores the historical flags and the strict gate.
        self.assertIn("STACK_PROTECTOR_FLAGS := -fno-stack-protector", makefile)
        status = (ROOT / "P0-REMEDIATION-STATUS.md").read_text()
        self.assertIn("P0 is not complete", status)

    def test_hostile_input_corpus_is_part_of_the_test_gate(self):
        runner = (ROOT / "scripts/run-tests.sh").read_text()
        self.assertTrue((ROOT / "tests/test_hostile_input.cpp").is_file())
        self.assertIn("tests/test_hostile_input.cpp", runner)
        self.assertIn('-fsanitize=address,undefined \\\n    -I"$test_tmp_dir" -I"$PWD/build" -Isrc/kext tests/test_hostile_input.cpp', runner)

    def test_malformed_packet_local_frames_never_stop_the_runtime(self):
        rx = (ROOT / "src/kext/Ath10kRX.hpp").read_text()
        self.assertIn("inline void rxBatchDrop(", rx)
        self.assertIn("stagedDrops[reason]", rx)
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        # 帧级畸形输入只记 drop reason，不返回运行级错误。
        self.assertIn("Ath10k::rxBatchDrop(_connection, _rxBatch, Ath10k::ConnectionState::Peer)", device)
        self.assertIn("Ath10k::rxBatchDrop(_connection, _rxBatch, Ath10k::ConnectionState::Length)", device)
        # 同一函数里的致命返回只允许是 DMA/所有权不变量。
        for fatal in ("htt-rx-buffer-id", "htt-rx-duplicate-buffer", "htt-paddr-not-pending"):
            self.assertIn(f'return "{fatal}"', device)
        connection = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        for fatal in ("htt-rx-buffer-id", "htt-rx-duplicate-buffer", "htt-paddr-not-pending"):
            self.assertIn(f'{{ "{fatal}", RuntimeFaultClass::Fatal }}', connection)

    def test_status_marks_remaining_p0_blockers(self):
        status = (ROOT / "P0-REMEDIATION-STATUS.md").read_text()
        self.assertIn("P0-02", status)
        self.assertIn("P0-03", status)
        self.assertIn("NOT COMPLETE", status)

    def test_controlled_rebuild_policy_is_bounded_and_shared(self):
        policy = (ROOT / "src/kext/Ath10kRecoveryPolicy.hpp").read_text()
        self.assertIn("kRecoveryMaxRestarts", policy)
        self.assertIn("kRecoveryCooldownMs", policy)
        self.assertIn("kRecoveryStableMs", policy)
        self.assertIn("extern RecoveryPolicy g_recoveryPolicy;", policy)
        # 预算必须跨实例存活：定义在设备实现文件，而不是实例成员。
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        self.assertIn("Ath10k::RecoveryPolicy Ath10k::g_recoveryPolicy", device)
        self.assertIn("Ath10k::recoveryNoteRuntimeStop(Ath10k::g_recoveryPolicy", device)
        self.assertIn("Ath10k::recoveryNoteRuntimeActive(Ath10k::g_recoveryPolicy", device)
        control = (ROOT / "src/control/Ath10kUserClient.cpp").read_text()
        restart = control[control.index("bool Ath10kPCIDevice::requestDeviceRestart("):]
        restart = restart[: restart.index("IOReturn Ath10kPCIDevice::controlRestartFailed(")]
        self.assertIn("Ath10k::recoveryRestartAllowed(Ath10k::g_recoveryPolicy", restart)
        self.assertIn("Ath10k::recoveryNoteRestartAccepted(Ath10k::g_recoveryPolicy", restart)
        # 终止失败的重试不能等待冷却或重复扣预算。
        self.assertIn("_restartPolicyCharged", restart)
        runner = (ROOT / "scripts/run-tests.sh").read_text()
        self.assertIn("tests/test_recovery_policy.cpp", runner)
        self.assertTrue((ROOT / "tests/test_recovery_policy.cpp").is_file())

if __name__ == "__main__":
    unittest.main()
