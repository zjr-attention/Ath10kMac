import plistlib
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INFO = ROOT / "templates/Ath10kMac.kext/Contents/Info.plist"
KMOD = ROOT / "src/kext/kmod_info.c"
USERCLIENT = ROOT / "src/control/Ath10kUserClient.cpp"
PCIDEVICE = ROOT / "src/kext/Ath10kPCIDevice.cpp"
RECOVERY = ROOT / "tests/test_recovery.cpp"
APP_BUILD = ROOT / "scripts/build-connectivity.sh"
SEMVER = re.compile(r"^\d+\.\d+\.\d+$")


class VersionSyncTests(unittest.TestCase):
    def setUp(self):
        self.info = plistlib.loads(INFO.read_bytes())
        self.version = self.info["CFBundleVersion"]

    def test_info_plist_is_semver_and_internally_consistent(self):
        self.assertRegex(self.version, SEMVER)
        self.assertEqual(self.info["CFBundleShortVersionString"], self.version)
        self.assertEqual(self.info["OSBundleCompatibleVersion"], self.version)

    def test_kext_sources_use_the_same_version(self):
        cases = [
            (KMOD, r'KMOD_EXPLICIT_DECL\([^,]+,\s*"([^"]+)"'),
            (USERCLIENT, r'strlcpy\(reinterpret_cast<char \*>\(o\.data \+ 68\), "([^"]+)"'),
            (PCIDEVICE, r"ATH10K_LOG_RAW_AT\(Ath10k::LogLevel::Warn, \"Ath10kMac: start v([0-9.]+)"),
            (PCIDEVICE, r"services in ([0-9.]+)\\n"),
            (PCIDEVICE, r'setProperty\("Ath10kDriverVersion", "([^"]+)"\)'),
            (RECOVERY, r'response\.data \+ 68\), "([^"]+)"'),
        ]
        for path, pattern in cases:
            matches = re.findall(pattern, path.read_text(encoding="utf-8"))
            self.assertTrue(matches, f"version pattern not found in {path}: {pattern}")
            for found in matches:
                self.assertEqual(found, self.version, f"stale version in {path}: {found}")

    def test_app_version_is_derived_from_kext_info_plist(self):
        script = APP_BUILD.read_text(encoding="utf-8")
        self.assertIn(
            "plutil -extract CFBundleShortVersionString raw -o - templates/Ath10kMac.kext/Contents/Info.plist",
            script,
        )
        self.assertIn("<key>CFBundleShortVersionString</key><string>${app_version}</string>", script)
        self.assertIn("<key>CFBundleVersion</key><string>${app_version}</string>", script)
        self.assertNotRegex(script, r"CFBundle(?:ShortVersionString|Version)</key><string>\d+\.\d+\.\d+")

    def test_fork_bundle_identifiers_are_distinct_and_consistent(self):
        kext_id = "com.github.zjr-attention.Ath10kMac.ethernet"
        app_id = "com.github.zjr-attention.Ath10kMacApp"
        self.assertEqual(self.info["CFBundleIdentifier"], kext_id)
        for personality in self.info["IOKitPersonalities"].values():
            self.assertEqual(personality["CFBundleIdentifier"], kext_id)
        self.assertIn(f"KMOD_EXPLICIT_DECL({kext_id},", KMOD.read_text(encoding="utf-8"))
        self.assertIn(f"<key>CFBundleIdentifier</key><string>{app_id}</string>", APP_BUILD.read_text(encoding="utf-8"))
        for script in (ROOT / "scripts/configure-open-network.py", ROOT / "scripts/configure-regulatory.py"):
            text = script.read_text(encoding="utf-8")
            self.assertIn('template["CFBundleIdentifier"]', text)
            self.assertIn('obj[key] = template[key]', text)
        self.assertNotIn("br.com.jonasw8", INFO.read_text(encoding="utf-8"))
        self.assertNotIn("br.com.jonasw8", KMOD.read_text(encoding="utf-8"))
        self.assertNotIn("br.com.jonasw8", APP_BUILD.read_text(encoding="utf-8"))
        # App 只使用本仓库的 Keychain 命名空间。
        self.assertNotIn("br.com.jonasw8", (ROOT / "app/Ath10kSSID.h").read_text(encoding="utf-8"))
        # 上一版 fork 的标识不应再出现在产品身份与 Keychain 命名空间中。
        for path in (INFO, KMOD, APP_BUILD, ROOT / "app/Ath10kSSID.h"):
            self.assertNotIn("io.github.zjrfork", path.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
