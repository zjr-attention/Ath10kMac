"""发布件签名状态与完整性记录契约（R36）。

ad-hoc 签名下 codesign --verify 恒通过，不能当作来源证明。发布流程必须显式
记录签名/公证状态与每个二进制的 SHA-256，让使用者能自己核对。
"""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = (ROOT / ".github/workflows/ath10kmac-release.yml").read_text(encoding="utf-8")


class ReleasePackagingTests(unittest.TestCase):
    def test_build_info_records_signing_and_digests(self):
        self.assertIn("Kext signing: %s", WORKFLOW)
        self.assertIn("App signing: %s", WORKFLOW)
        self.assertIn("Notarized: no", WORKFLOW)
        self.assertIn("Artifact SHA-256:", WORKFLOW)
        self.assertIn('codesign -dv build/out/Ath10kMac.kext', WORKFLOW)

    def test_summary_states_artifacts_are_unsigned(self):
        self.assertIn("not** Developer ID signed or notarized", WORKFLOW)

    def test_transport_checksum_is_still_verified(self):
        self.assertIn("sha256sum --check --strict ./*.sha256", WORKFLOW)


if __name__ == "__main__":
    unittest.main()
