import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class LoggingContractTests(unittest.TestCase):
    def test_kernel_io_log_calls_cannot_bypass_build_switch(self):
        offenders = []
        for path in (ROOT / "src/kext").rglob("*"):
            if path.suffix not in {".cpp", ".hpp"} or path.name == "Ath10kDebug.hpp":
                continue
            for line_no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                if re.search(r"\bIOLog\s*\(", line):
                    offenders.append(f"{path.relative_to(ROOT)}:{line_no}:{line.strip()}")
        self.assertEqual(offenders, [], "direct IOLog bypasses ATH10K_DEBUG_LOG:\n" + "\n".join(offenders))
        debug = (ROOT / "src/kext/Ath10kDebug.hpp").read_text(encoding="utf-8")
        self.assertIn("ATH10K_LOG_RAW_AT", debug)
        self.assertIn("#if ATH10K_DEBUG_LOG && defined(KERNEL)", debug)
        self.assertRegex(debug, r"(?s)#define ATH10K_LOG_RAW_AT\(level, fmt, \.\.\.\).*?IOLog\(fmt, ##__VA_ARGS__\)")

    def test_connection_events_use_one_category_and_stable_event_names(self):
        kext = "\n".join(
            (ROOT / p).read_text(encoding="utf-8")
            for p in ("src/network/ethernet/Ath10kNetwork.cpp", "src/control/Ath10kUserClient.cpp", "src/kext/Ath10kPCIDevice.cpp")
        )
        app = (ROOT / "app/Main.mm").read_text(encoding="utf-8")
        required = (
            "[connection] ap-mlme",
            "[connection] eapol-tx-complete",
            "[connection] rollback",
            "[connection] disconnect-begin",
            "[connection] port-authorized",
            "[connection] timeout",
            "[connection] association-complete",
            "[connection] channel-switch-drain",
            "[connection] channel-switch-complete",
            "[connection] disconnect-complete",
            "[connection] tx-watchdog",
            "[connection] app-cancel",
            "[connection] app-disconnect",
            "[connection] eapol-tx-submit",
            "[connection] peer-state",
            "[connection] security-indication",
        )
        for event in required:
            self.assertIn(event, kext, event)
        for event in (
            "[connection] wake-start",
            "[connection] wake-disconnect",
            "[connection] wake-scan-complete",
            "[connection] wake-scan-attempt",
        ):
            self.assertIn(event, app, event)


if __name__ == "__main__":
    unittest.main()
