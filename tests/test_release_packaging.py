"""发布件签名状态与完整性记录契约（R36）。

ad-hoc 签名下 codesign --verify 恒通过，不能当作来源证明。发布流程必须显式
记录签名/公证状态与每个二进制的 SHA-256，让使用者能自己核对。
"""
import unittest
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = (ROOT / ".github/workflows/ath10kmac-release.yml").read_text(encoding="utf-8")


class ReleasePackagingTests(unittest.TestCase):
    def test_third_party_actions_are_pinned_to_full_commit_sha(self):
        uses = re.findall(r"^\s*uses:\s*(\S+)", WORKFLOW, flags=re.MULTILINE)
        self.assertTrue(uses)
        for action in uses:
            self.assertRegex(action, r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+@[0-9a-f]{40}$")
        self.assertEqual(WORKFLOW.count("actions/checkout@d23441a48e516b6c34aea4fa41551a30e30af803"), 2)
        self.assertIn("actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9", WORKFLOW)
        self.assertIn("actions/download-artifact@9000827ccba6bdab643e8b6fd33ac0654aef8333", WORKFLOW)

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

    def test_mackernelsdk_is_vendored_without_gitmodules(self):
        self.assertFalse((ROOT / ".gitmodules").exists())
        self.assertNotIn("submodules: recursive", WORKFLOW)
        makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
        self.assertNotIn("git submodule update", makefile)
        self.assertIn("vendored MacKernelSDK directory", makefile)
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.assertNotIn("git clone --recurse-submodules", readme)
        self.assertNotIn("MacKernelSDK 子模块", readme)
        self.assertNotIn("MacKernelSDK submodule", readme)
        self.assertIn("vendored", readme.lower())
        self.assertTrue((ROOT / "MacKernelSDK/Library/x86_64/libkmod.a").is_file())


if __name__ == "__main__":
    unittest.main()
