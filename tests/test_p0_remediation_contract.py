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

    def test_stack_protector_is_not_misreported_as_enabled(self):
        makefile = (ROOT / "Makefile").read_text()
        status = (ROOT / "P0-REMEDIATION-STATUS.md").read_text()
        self.assertIn("-fno-stack-protector", makefile)
        self.assertIn("P0 is not complete", status)

    def test_stack_protector_stays_opt_in_and_gated(self):
        makefile = (ROOT / "Makefile").read_text()
        self.assertIn("STACK_PROTECTOR ?= 0", makefile)
        self.assertIn("STACK_PROTECTOR_FLAGS := -fstack-protector-strong", makefile)
        self.assertIn("STACK_PROTECTOR_SYMBOL_ARGS := --allow-kernel-canary", makefile)
        self.assertIn("check-kext-symbols.py $(STACK_PROTECTOR_SYMBOL_ARGS)", makefile)

    def test_status_marks_remaining_p0_blockers(self):
        status = (ROOT / "P0-REMEDIATION-STATUS.md").read_text()
        self.assertIn("P0-02", status)
        self.assertIn("P0-03", status)
        self.assertIn("NOT COMPLETE", status)

if __name__ == "__main__":
    unittest.main()
