"""监管域生成物与钉死输入的一致性（R38）。

scripts/generate-regulatory.py 从 regulatory/{db.txt,regd.h,regd_common.h} 生成
src/kext/Ath10kRegulatoryData.hpp。数据决定可用信道与功率上限，因此输入必须由
SHA256 钉死，且生成的 --check 必须与提交的头文件逐字节一致（防止数据被替换或
头文件被手改后放宽限制）。
"""
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/generate-regulatory.py"
HEADER = ROOT / "src/kext/Ath10kRegulatoryData.hpp"


class RegulatoryDataSyncTests(unittest.TestCase):
    def test_inputs_are_pinned_by_sha256(self):
        text = SCRIPT.read_text(encoding="utf-8")
        self.assertIn("PINNED_SHA256", text)
        for name in ("db.txt", "regd.h", "regd_common.h"):
            self.assertIn(f'"{name}": "', text)
        self.assertIn("verify_inputs()", text)

    def test_generated_header_matches_pinned_inputs(self):
        result = subprocess.run(
            [sys.executable, str(SCRIPT), "--check"],
            capture_output=True,
            text=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("up to date", result.stdout)
        self.assertTrue(HEADER.is_file())


if __name__ == "__main__":
    unittest.main()
