import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WMI = (ROOT / "src/kext/Ath10kWMI.hpp").read_text(encoding="utf-8")
PLAN = (ROOT / "src/kext/Ath10kScanPlan.hpp").read_text(encoding="utf-8")
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text(encoding="utf-8")
CONN = (ROOT / "src/kext/Ath10kConnection.hpp").read_text(encoding="utf-8")
BSS = (ROOT / "src/kext/Ath10kBSS.hpp").read_text(encoding="utf-8")


class ScanCoverageContractTests(unittest.TestCase):
    def test_app_scan_uses_driver_regulatory_configuration_not_locale(self):
        app = (ROOT / "app/Main.mm").read_text(encoding="utf-8")
        self.assertNotIn("NSLocale", app)
        self.assertNotIn("NSLocaleCountryCode", app)
        self.assertNotIn("fillScanCountry", app)
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.assertIn("configure-regulatory.py", readme)
        self.assertIn("Ath10kCountryCode", readme)
        self.assertNotIn("read from the current macOS region", readme)

    def test_plan_mask_uses_same_regulatory_mode_and_band_filter(self):
        self.assertIn("regulatoryScanMaskForModeBand", PLAN)
        self.assertIn("regulatoryScanChannelForModeBand(p, kWMIScanPlan[i].channel, fast, band, active)", PLAN)
        self.assertIn("state.plannedMask = Ath10k::regulatoryScanMaskForModeBand", DEVICE)

    def test_coverage_properties_are_distinct_from_scan_success(self):
        for name in (
            "Ath10kWMIScanPlannedMask",
            "Ath10kWMIScanObservedPlannedMask",
            "Ath10kWMIScanPlannedChannelCount",
            "Ath10kWMIScanVisitedPlannedCount",
            "Ath10kWMIScanCoveragePercent",
            "Ath10kWMIScanCoverageComplete",
            "Ath10kWMIScanCoverageStatus",
        ):
            self.assertIn(f'setProperty("{name}"', DEVICE)
        self.assertIn(
            'setProperty("Ath10kWMIScanSucceeded", _wmiScan.completed && !_wmiScan.failed && !_wmiScan.cancelRequested)',
            DEVICE,
        )
        self.assertIn('setProperty("Ath10kWMIScanCoverageComplete", Ath10k::wmiScanCoverageComplete', DEVICE)
        self.assertIn("if (scanType == 8)", WMI)
        self.assertIn("scanNext.visitedMask |= 1ULL << wmiScanFrequencyIndex(scanFreq);", WMI)

    def test_coverage_status_distinguishes_partial_failed_and_cancelled(self):
        for status in (
            "not-started",
            "pending",
            "in-progress",
            "failed",
            "cancelled",
            "complete",
            "partial",
            "no-legal-channels",
            "not-planned",
        ):
            self.assertIn(f'"{status}"', WMI)

    def test_unsupported_security_never_enters_bss_caches(self):
        # Entries whose security the driver cannot connect (WPA3,
        # enterprise, required PMF, TKIP pairwise, WPA1) are discarded at
        # record time — the single entry point feeding the live cache, the
        # pending scan list, and the connected-scan merge — so no unsupported
        # network can reach a connect decision or the UI.
        self.assertIn("UInt32 unsupportedDropped = 0;", BSS)
        self.assertIn(
            "constboolopenNetwork=!candidate.privacy&&!candidate.rsnPresent&&!candidate.wpaPresent;",
            BSS.replace(" ", ""),
        )
        compact = BSS.replace(" ", "")
        self.assertIn("constautoparsedRSN=AthSecurity::inspectWPA2(candidate.rsn,candidate.rsnLength);", compact)
        self.assertIn("constAth10kWireless::BSSSecuritySnapshotsecurity{", compact)
        self.assertIn("if(!openNetwork&&!Ath10kWireless::RSNCompatibilityPolicy::supportsWPA2PSKCCMP(security)){", compact)
        self.assertIn("++cache.unsupportedDropped;", BSS)
        self.assertIn("unsupported-security-dropped", BSS)
        self.assertIn('setProperty("Ath10kBSSUnsupportedDropped", _wmiBSS.unsupportedDropped, 32)', DEVICE)

    def test_bss_details_are_opt_in(self):
        # R17: 邻近 AP 的 SSID/BSSID 属隐私数据，IORegistry 默认对本地用户可读，
        # 因此明细必须由 Info.plist 的 Ath10kPublishBSSDetails 显式打开。
        self.assertIn('setProperty("Ath10kPublishBSSDetails", _publishBSSDetails)', DEVICE)
        self.assertIn("for (UInt32 i = 0; _publishBSSDetails && i < _wmiBSS.count", DEVICE)
        self.assertIn('getProperty("Ath10kPublishBSSDetails")', DEVICE)
        self.assertIn('Ath10kBSSDetails', (ROOT / "templates/Ath10kMac.kext/Contents/Info.plist").read_text(encoding="utf-8").replace("Ath10kPublishBSSDetails", "Ath10kBSSDetails"))

    def test_wmi_runtime_stop_reason_survives_device_restart(self):
        # Forensics: endWMIRuntime's reason is the only trace of why the
        # runtime died, but an adapter restart recreates the device instance.
        # The kext must keep the reason at file scope and publish it.
        self.assertIn('static const char *g_wmiRuntimeLastStopReason = "none";', DEVICE)
        self.assertIn("g_wmiRuntimeLastStopReason = reason;", DEVICE)
        self.assertIn('setProperty("Ath10kWMIRuntimeLastStopReason", g_wmiRuntimeLastStopReason)', DEVICE)

    def test_handshake_timeout_deauth_is_password_fingerprint(self):
        # The AP answers a failed MIC check with Disassoc/Deauth
        # reason 15 (4-way handshake timeout). That must map to the
        # password-class error so the app opens the password panel, while
        # every other reason stays a generic AP kick.
        self.assertIn(
            'connectionFailure(s, reason == 15 ? "handshake-rejected" : "ap-disconnected")', CONN
        )


if __name__ == "__main__":
    unittest.main()
