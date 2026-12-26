"""Source-order checks; real IOKit callbacks require macOS hardware."""

import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
P = (ROOT / "src/runtime/Ath10kPower.cpp").read_text()
D = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()


class PMDiagnostics(unittest.TestCase):
    def test_observer_has_no_hardware_transition(self):
        general = P.split("IOReturn Ath10kPCIDevice::generalPowerObserver(", 1)[1].split(
            "void Ath10kPCIDevice::preparePMObservers(", 1
        )[0]
        self.assertIn("PMTraceEvent::GeneralRoot", general)
        for token in (
            "requestPowerEvent(",
            "acknowledgeSleepWakeNotification(",
            "vetoSleepWakeNotification(",
            "runAction(",
        ):
            self.assertNotIn(token, general)
        observer = P.split("class Ath10kPMProviderObserver :", 1)[1].split("OSDefineMetaClassAndStructors", 1)[0]
        self.assertEqual(observer.count("return kIOPMAckImplied;"), 2)
        self.assertNotIn("requestPowerEvent(", observer)

    def test_observer_lifetime(self):
        release = P.split("void Ath10kPCIDevice::releasePMObservers()", 1)[1]
        self.assertLess(release.index("deRegisterInterestedDriver"), release.index("_pmProviderObserver->release()"))
        for name, end in [("stop(IOService *provider)", "void Ath10kPCIDevice::free()"), ("free()", "super::free();")]:
            body = D.split("void Ath10kPCIDevice::" + name, 1)[1].split(end, 1)[0]
            self.assertLess(body.index("cancelDeferredProbe()"), body.index("releasePMObservers()"))
            self.assertLess(body.index("releasePMObservers()"), body.index("preparePowerTeardown()"))
            self.assertLess(body.index("preparePowerTeardown()"), body.index("PMstop()"))
            self.assertLess(body.index("PMstop()"), body.index("pmTracePublish(_pci, true)"))
            self.assertLess(body.index("pmTracePublish(_pci, true)"), body.index("releaseWMIRuntime()"))

    def test_policy_maker_registers_once_without_waiting(self):
        body = P.split("IOReturn Ath10kPCIDevice::registerWithPolicyMaker(", 1)[1].split(
            "IOReturn Ath10kPCIDevice::generalPowerObserver(", 1
        )[0]
        self.assertNotIn("IOEthernetController::registerWithPolicyMaker(policyMaker)", body)
        self.assertIn("policyMaker->registerPowerDriver(this, states, 2)", body)
        self.assertIn("else if (_pmRegistrationSubmitted)", body)
        self.assertIn("kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn", body)
        self.assertNotIn("IOSleep(", body)
        self.assertNotIn("waitForInitialPower(", body)
        self.assertIn("return result;", body)

    def test_snapshot_is_not_a_power_command(self):
        body = P.split("void Ath10kPCIDevice::pmTraceSnapshot(", 1)[1].split(
            "void Ath10kPCIDevice::pmTraceRuntimeSample(", 1
        )[0]
        self.assertIn("selfPresent ? getPowerState() : 0xffffffffu", body)
        self.assertIn("providerPresent ? provider->getPowerState() : 0xffffffffu", body)
        self.assertNotIn("changePowerStateTo(", body)

    def test_interface_published_only_after_runtime_arming(self):
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        self.assertIn("attachInterface(&_networkInterface, false)", network)
        body = D.split("void Ath10kPCIDevice::runDeferredProbe()", 1)[1].split(
            "void Ath10kPCIDevice::cancelDeferredProbe()", 1
        )[0]
        self.assertLess(body.index("waitForInitialPower()"), body.index("armingResult = _wmiWorkLoop->runAction"))
        self.assertLess(
            body.index("armingResult = _wmiWorkLoop->runAction"), body.index("_networkInterface->registerService()")
        )

    def test_no_direct_pci_restore_after_pmstop(self):
        body = D.split("void Ath10kPCIDevice::stop(IOService *provider)", 1)[1].split(
            "bool Ath10kPCIDevice::prepareDeviceDMAMapper()", 1
        )[0]
        for part in body.split("PMstop();")[1:]:
            self.assertNotIn("configWrite16(", part)
            self.assertNotIn("setBusMasterEnable(", part)
