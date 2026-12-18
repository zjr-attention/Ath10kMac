import importlib.util
from pathlib import Path
import plistlib
import tempfile
import unittest

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("regconfig", root / "scripts/configure-regulatory.py")
config = importlib.util.module_from_spec(spec)
spec.loader.exec_module(config)


class RegulatoryConfigTests(unittest.TestCase):
    def test_legacy_local_overlay_migrates_identity_and_version(self):
        template = plistlib.loads((root / "templates/Ath10kMac.kext/Contents/Info.plist").read_bytes())
        with tempfile.TemporaryDirectory() as temp:
            p = Path(temp) / "Info.plist"
            old = plistlib.loads((root / "templates/Ath10kMac.kext/Contents/Info.plist").read_bytes())
            old["CFBundleIdentifier"] = "br.com.jonasw8.driver.ath10kmac"
            old["CFBundleShortVersionString"] = old["CFBundleVersion"] = old["OSBundleCompatibleVersion"] = "1.0.9"
            for personality in old["IOKitPersonalities"].values():
                personality["CFBundleIdentifier"] = "br.com.jonasw8.driver.ath10kmac"
            p.write_bytes(plistlib.dumps(old))
            config.configure(p, "BR", True, 7)
            migrated = plistlib.loads(p.read_bytes())
            self.assertEqual(migrated["CFBundleIdentifier"], template["CFBundleIdentifier"])
            self.assertEqual(migrated["CFBundleVersion"], template["CFBundleVersion"])
            for personality in migrated["IOKitPersonalities"].values():
                self.assertEqual(personality["CFBundleIdentifier"], template["CFBundleIdentifier"])
                self.assertEqual(personality["Ath10kCountryCode"], "BR")

    def test_previous_fork_overlay_migrates_to_current_identity(self):
        template = plistlib.loads((root / "templates/Ath10kMac.kext/Contents/Info.plist").read_bytes())
        with tempfile.TemporaryDirectory() as temp:
            p = Path(temp) / "Info.plist"
            old = plistlib.loads((root / "templates/Ath10kMac.kext/Contents/Info.plist").read_bytes())
            old["CFBundleIdentifier"] = "io.github.zjrfork.driver.ath10kmac"
            old["CFBundleShortVersionString"] = old["CFBundleVersion"] = old["OSBundleCompatibleVersion"] = "1.0.10"
            for personality in old["IOKitPersonalities"].values():
                personality["CFBundleIdentifier"] = "io.github.zjrfork.driver.ath10kmac"
            p.write_bytes(plistlib.dumps(old))
            config.configure(p, "BR", True, 7)
            migrated = plistlib.loads(p.read_bytes())
            self.assertEqual(migrated["CFBundleIdentifier"], template["CFBundleIdentifier"])
            self.assertEqual(migrated["CFBundleVersion"], template["CFBundleVersion"])
            for personality in migrated["IOKitPersonalities"].values():
                self.assertEqual(personality["CFBundleIdentifier"], template["CFBundleIdentifier"])

    def test_both_boards_and_atomic_invalid_input(self):
        with tempfile.TemporaryDirectory() as temp:
            p = Path(temp) / "Info.plist"
            p.write_bytes((root / "templates/Ath10kMac.kext/Contents/Info.plist").read_bytes())
            config.configure(p, "BR", True, 7)
            obj = plistlib.loads(p.read_bytes())
            for name in ("QCA6174", "QCA9377"):
                board = obj["IOKitPersonalities"][name]
                self.assertEqual(
                    (board["Ath10kCountryCode"], board["Ath10kIndoor"], board["Ath10kTxPowerDbm"]), ("BR", True, 7)
                )
                self.assertFalse(board["Ath10kOpenConnect"])
            before = p.read_bytes()
            for country, power in [("br", 7), ("ZZ", 7), ("BR", 0), ("BR", 11)]:
                with self.assertRaises(ValueError):
                    config.configure(p, country, True, power)
                self.assertEqual(p.read_bytes(), before)
