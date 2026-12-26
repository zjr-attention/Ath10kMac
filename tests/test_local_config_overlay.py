"""本地配置覆盖层契约（R39）。

configure-open-network.py / configure-regulatory.py 曾经默认直接改写受版本控制
的 templates/Ath10kMac.kext/Contents/Info.plist，一次 --ssid/--bssid 配置就会把
测试 AP 的 SSID/BSSID 留在仓库里并可能随发布件分发。现在默认写 build/local/
覆盖层，由 Makefile 优先打包。
"""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TEMPLATE_DEFAULT = (
    'default=Path(__file__).resolve().parents[1] / "templates/Ath10kMac.kext/Contents/Info.plist",'
)


class LocalConfigOverlayTests(unittest.TestCase):
    def test_configure_scripts_default_to_local_overlay(self):
        for name in ("configure-open-network.py", "configure-regulatory.py"):
            text = (ROOT / "scripts" / name).read_text(encoding="utf-8")
            self.assertIn("def ensure_local_copy(path):", text, name)
            self.assertIn('"build/local/Info.plist"', text, name)
            self.assertNotIn(TEMPLATE_DEFAULT, text, name)

    def test_makefile_prefers_local_overlay(self):
        text = (ROOT / "Makefile").read_text(encoding="utf-8")
        self.assertIn("KEXT_INFO_LOCAL := $(BUILD_DIR)/local/Info.plist", text)
        self.assertIn("KEXT_INFO := $(if $(wildcard $(KEXT_INFO_LOCAL)),$(KEXT_INFO_LOCAL),$(KEXT_TEMPLATE)/Contents/Info.plist)", text)
        self.assertIn('cp "$(KEXT_INFO)" "$(OUT_KEXT)/Contents/Info.plist"', text)


    def test_app_build_validates_name_and_version(self):
        # R41: app 名会被拼进 build/ 路径，版本号会原样嵌入 Info.plist 的 XML。
        text = (ROOT / "scripts" / "build-connectivity.sh").read_text(encoding="utf-8")
        self.assertIn("*/*)", text)
        self.assertIn("invalid app bundle name", text)
        self.assertIn("invalid CFBundleShortVersionString", text)
        self.assertIn("^[0-9]+\\.[0-9]+\\.[0-9]+$", text)

if __name__ == "__main__":
    unittest.main()
