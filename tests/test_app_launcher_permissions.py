import stat
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class AppLauncherPermissionTests(unittest.TestCase):
    def test_run_connectivity_is_executable_in_source_tree(self):
        launcher = ROOT / "scripts/run-connectivity.sh"
        mode = launcher.stat().st_mode
        self.assertTrue(mode & stat.S_IXUSR, "run-connectivity.sh must be executable for direct launch")
        self.assertTrue(mode & stat.S_IXGRP, "run-connectivity.sh must be group-executable")
        self.assertTrue(mode & stat.S_IXOTH, "run-connectivity.sh must be world-executable")


if __name__ == "__main__":
    unittest.main()
