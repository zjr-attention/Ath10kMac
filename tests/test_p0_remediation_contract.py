import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class P0RemediationContractTests(unittest.TestCase):
    def test_refill_allocation_is_the_only_new_htt_retry(self):
        src = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        start = src.index("inline bool runtimeStateErrorRetryable(")
        end = src.index("// 关联级错误", start)
        body = src[start:end]
        self.assertIn('sameText(reason, "htt-refill-allocation")', body)
        self.assertNotIn('sameText(reason, "htt-refill-buffer-sync")', body)
        self.assertNotIn('sameText(reason, "htt-refill-ring-sync")', body)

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

    def test_status_marks_remaining_p0_blockers(self):
        status = (ROOT / "P0-REMEDIATION-STATUS.md").read_text()
        self.assertIn("P0-02", status)
        self.assertIn("P0-03", status)
        self.assertIn("NOT COMPLETE", status)

if __name__ == "__main__":
    unittest.main()
