import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# Compare against a space-free view: the committed source uses expanded spacing.
APP = (ROOT / "app/Main.mm").read_text().replace(" ", "")
POWER = (ROOT / "src/kext/Ath10kPower.cpp").read_text().replace(" ", "")


class WakeRecoveryTests(unittest.TestCase):
    def test_wake_uses_fresh_scan_before_legacy_link_shortcut(self):
        wake = APP.split("-(void)recoverAfterWake{", 1)[1].split("-(NSString*)connectionProgressForStatus:", 1)[0]
        self.assertLess(wake.index("if(_wakeFreshScan)"), wake.index("Thedriverkepttheconnectionthroughwake."))
        self.assertLess(wake.index("if(state&2u)"), wake.index("AthControl::Scan"))
        self.assertLess(wake.index("if(state&4u)"), wake.index("AthControl::Scan"))
        self.assertIn("_wakeScanAttempts>=3", wake)
        self.assertIn("if(!(status.flags&2u))", wake)
        self.assertIn("AthControl::Disconnect", wake)
        self.assertIn("[selfsavedPasswordForSSID:_connectedSSID].length", wake)
        self.assertIn("_manualDisconnect||(status.flags&4u)", wake)

    def test_manual_disconnect_and_rematch(self):
        self.assertIn("if(!_manualDisconnect&&!_autoConnectAttempted", APP)
        self.assertIn("_manualDisconnect=NO;", APP)
        self.assertIn("_session=YES;", APP)
        self.assertIn("if(_wakeFreshScan){\n\t\t\t_wakeRecoveryPending=YES;", APP)

    def test_capability_is_synchronous(self):
        self.assertIn("note->maxWaitForReply=0;", POWER)
        self.assertIn("argumentSize<sizeof(IOPMSystemCapabilityChangeParameters)", POWER)


if __name__ == "__main__":
    unittest.main()
