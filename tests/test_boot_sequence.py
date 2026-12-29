"""Source-order regressions; hardware concurrency is covered only on a real Mac."""

import unittest
from pathlib import Path

SOURCE = (Path(__file__).resolve().parents[1] / "src/kext/Ath10kPCIDevice.cpp").read_text()


class BootFixTests(unittest.TestCase):
    def test_deferred_power_checks_precede_dma_operations(self):
        body = SOURCE.split("void Ath10kPCIDevice::runDeferredProbe()\n{", 1)[1].split(
            "void Ath10kPCIDevice::cancelDeferredProbe()", 1
        )[0]
        mapper = body.index("if (prepareDeviceDMAMapper())")
        rings = body.index("if (allocateCERings())")
        self.assertLess(body.index("if (powerIOBlocked())"), mapper)
        self.assertIn("if (powerIOBlocked())", body[mapper:rings])
        self.assertIn("return;", body[:mapper])
        self.assertIn("return;", body[mapper:rings])
        self.assertIn(
            "if (targetReady && !powerIOBlocked() && !_dmaQuarantine && !_runtimeActive)\n                runDMATest();",
            body,
        )

    def test_target_check_precedes_state_clear(self):
        body = SOURCE.split("bool Ath10kPCIDevice::probeTarget()\n{", 1)[1].split(
            "void Ath10kPCIDevice::clearCEState(", 1
        )[0]
        self.assertLess(body.index("if (powerIOBlocked())"), body.index("if (!clearTargetProbeState())"))
        self.assertIn("return false;", body[: body.index("if (!clearTargetProbeState())")])
        self.assertIn("return false;", body[body.index("if (!clearTargetProbeState())"):])

    def test_build_identity_uses_version_not_tag(self):
        # 2026-12-13 user decision: build identification relies on the
        # Info.plist version; the temporary BootFix/BuildTag markers are no
        # longer generated in any build output or registry property. The
        # expected string is read from Info.plist so a version bump cannot
        # leave a stale assertion behind.
        import plistlib
        from pathlib import Path
        info = Path(__file__).resolve().parents[1] / "templates/Ath10kMac.kext/Contents/Info.plist"
        version = plistlib.loads(info.read_bytes())["CFBundleVersion"]
        self.assertNotIn("Ath10kBuildTag", SOURCE)
        self.assertNotIn("BootFix-B.3b", SOURCE)
        self.assertIn(f"start v{version}", SOURCE)

    def test_pm_tree_and_registration_order(self):
        body = SOURCE.split("if (_wmiLive.prepared && _wmiWorkLoop && prerequisitesReady && !powerIOBlocked()) {", 1)[
            1
        ].split("if (!_wmiLive.active && !powerIOBlocked())", 1)[0]
        self.assertNotIn("PMinit();", SOURCE)
        self.assertNotIn("joinPMtree(this);", SOURCE)
        self.assertNotIn("registerPowerDriver(", SOURCE)
        self.assertIn("waitForInitialPower()", SOURCE)
        self.assertLess(SOURCE.index("waitForInitialPower()"), SOURCE.index("armingResult = _wmiWorkLoop->runAction"))
        self.assertIn("armingResult = _wmiWorkLoop->runAction(controlWMIRuntime, this);", body)
        self.assertIn("if (armingResult != kIOReturnSuccess)", body)

    def test_no_synchronous_probe_fallback(self):
        body = SOURCE.split("bool Ath10kPCIDevice::start(IOService *provider)", 1)[1].split(
            "void Ath10kPCIDevice::deferredProbeCall", 1
        )[0]
        self.assertLess(body.index("thread_call_allocate_with_priority"), body.index("_pci->setBusMasterEnable(true)"))
        self.assertLess(body.index("if (!_deferredProbeCall)"), body.index("registerService();"))
        self.assertNotIn("runDeferredProbe();", body)
        self.assertIn("cancelDeferredProbe();", body)

    def test_active_only_after_arming(self):
        prepare = SOURCE.split("bool Ath10kPCIDevice::prepareWMIRuntime()", 1)[1].split(
            "IOReturn Ath10kPCIDevice::controlWMIRuntime", 1
        )[0]
        self.assertIn("_wmiLive.prepared = true;", prepare)
        self.assertNotIn("_wmiLive.active = true;", prepare)
        arm = SOURCE.split("IOReturn Ath10kPCIDevice::controlWMIRuntime", 1)[1].split(
            "const char *Ath10kPCIDevice::serviceRuntime", 1
        )[0]
        self.assertLess(arm.index("setTimeoutMS(10)"), arm.index("_wmiLive.active = true;"))
        self.assertLess(arm.index("prepareRuntimePower()"), arm.index("_wmiLive.active = true;"))
        self.assertLess(arm.index("startRuntimeWorkerIRQ()"), arm.index("_wmiLive.active = true;"))
        self.assertLess(arm.index("_wmiLive.active = true;"), arm.index('"Ath10kRecoveryPhase", "ready"'))

    def test_release_requires_host_regressions(self):
        workflow = (Path(__file__).resolve().parents[1] / ".github/workflows/ath10kmac-release.yml").read_text()
        self.assertIn("needs: host-regression", workflow)
        self.assertIn("run: sh scripts/run-tests.sh", workflow)
        self.assertIn("run: sh scripts/run-maintenance-tests.sh", workflow)
        self.assertIn("needs: build", workflow)

    def test_runtime_irq_handoff_state_is_published(self):
        self.assertIn('setProperty("Ath10kBootstrapIRQEnabled", _irqEnabled)', SOURCE)
        self.assertIn('setProperty("Ath10kRuntimeIRQArmed", _runtimeIRQArmed)', SOURCE)
        self.assertIn('setProperty("Ath10kRuntimeInterruptsEnabled", _runtimeInterruptsEnabled)', SOURCE)
        self.assertIn('setProperty("Ath10kRuntimeIRQMaskFailed", _runtimeIRQLock && runtimeIRQMaskFailure())', SOURCE)
