import os
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/build-kext.sh"


class BuildModeTests(unittest.TestCase):
    def test_script_accepts_release_debug_or_no_argument(self):
        text = SCRIPT.read_text(encoding="utf-8")
        self.assertTrue(os.access(SCRIPT, os.X_OK))
        self.assertIn("[release|debug]", text)
        self.assertIn("mode=${1:-all}", text)
        self.assertIn("build_variant debug", text)
        self.assertIn("build_variant release", text)
        self.assertIn("debug_level=1", text)
        self.assertIn("debug_level=3", text)
        # 生命周期日志在 release 也保留，但通过变量传入而不是写死在 make 调用里。
        self.assertIn("lifecycle_log=1", text)
        self.assertIn('LIFECYCLE_LOG="$lifecycle_log"', text)

    def test_script_rejects_unknown_mode_before_building(self):
        result = subprocess.run(
            [str(SCRIPT), "profile"],
            cwd=ROOT,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.assertEqual(result.returncode, 2)
        self.assertIn("usage:", result.stderr)
        self.assertNotIn("Building", result.stdout)

    def test_makefile_has_no_release_or_debug_targets_and_keeps_out_release(self):
        text = (ROOT / "Makefile").read_text(encoding="utf-8")
        self.assertNotRegex(text, r"(?m)^release[: ]")
        self.assertNotRegex(text, r"(?m)^debug[: ]")
        self.assertNotIn("REQUESTED_BUILD_MODES", text)
        self.assertRegex(text, r"(?m)^kext:\n")
        self.assertRegex(text, r"(?m)^kext-variant:")
        self.assertIn("+@./scripts/build-kext.sh", text)
        script = SCRIPT.read_text(encoding="utf-8")
        self.assertLess(script.index("build_variant debug"), script.index("build_variant release"))

    def test_documented_build_commands_use_script_modes(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.assertNotIn("make release", readme)
        self.assertNotIn("make debug", readme)
        self.assertIn("./scripts/build-kext.sh release", readme)
        self.assertIn("./scripts/build-kext.sh debug", readme)
        self.assertIn("./scripts/build-kext.sh [release|debug]", readme)
        workflow = (ROOT / ".github/workflows/ath10kmac-release.yml").read_text(encoding="utf-8")
        self.assertIn("./scripts/build-kext.sh release", workflow)


if __name__ == "__main__":
    unittest.main()
