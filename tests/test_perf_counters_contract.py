import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEBUG = (ROOT / "src/kext/Ath10kDebug.hpp").read_text()
PERF = (ROOT / "src/kext/Ath10kPerformance.hpp").read_text()
NETWORK = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
DRIVER_SOURCES = (
    "src/kext/Ath10kPCIDevice.cpp",
    "src/network/ethernet/Ath10kNetwork.cpp",
    "src/runtime/Ath10kPower.cpp",
    "src/runtime/Ath10kRuntime.cpp",
    "src/control/Ath10kUserClient.cpp",
)
# App 通过 IORegistryEntryCreateCFProperty 直接读取的属性，release 必须保留。
RELEASE_PROPERTIES = {
    "Ath10kWiFiEnabled",
    "Ath10kDataRxBytes",
    "Ath10kDataTxBytes",
    "Ath10kWMIRuntimeStatus",
}


def switch_value(expression: str, switch: str) -> bool:
    """只解析本项目用到的 #if 形式（单个开关或它的取反）。"""
    expression = expression.strip()
    if expression.startswith("!"):
        return not switch_value(expression[1:], switch)
    return switch in expression


def under_switch(source: str, needle: str, switch: str) -> bool:
    """该语句是否位于指定开关最近的生效分支里（支持嵌套的 #if 块）。"""
    index = source.find(needle)
    if index < 0:
        return False
    stack = []
    for line in source[:index].split("\n"):
        stripped = line.strip()
        if stripped.startswith("#if"):
            expression = stripped[3:]
            stack.append((expression, switch_value(expression, switch)))
        elif stripped.startswith("#endif"):
            if stack:
                stack.pop()
        elif stripped.startswith(("#else", "#elif")) and stack:
            expression, value = stack[-1]
            stack[-1] = (expression, not value)
    for expression, value in reversed(stack):
        if switch in expression:
            return value
    return False


def guarded(source: str, needle: str) -> bool:
    """该语句必须落在 #if ATH10K_PERF_COUNTERS 与 #endif 之间。"""
    return under_switch(source, needle, "ATH10K_PERF_COUNTERS")


def unguarded_property_publishes(source: str):
    """返回没有被任何 #if 诊断开关包住的 setProperty 发布点。"""
    depth = 0
    found = []
    for number, line in enumerate(source.split("\n"), 1):
        stripped = line.strip()
        if stripped.startswith("#if"):
            depth += 1
            continue
        if stripped.startswith("#endif"):
            depth = max(0, depth - 1)
            continue
        if stripped.startswith(("#else", "#elif")):
            continue
        if depth or "setProperty(" not in line or "ATH10K_DIAG_PROP" in line:
            continue
        match = re.search(r'setProperty\(\s*"([^"]+)"', line)
        if match:
            found.append((number, match.group(1)))
    return found


class PerfCountersContract(unittest.TestCase):
    def test_counters_are_debug_only(self):
        # R09-D 侦测计数只在 debug 构建（DEBUG_LEVEL>=3）编译，release 零开销。
        self.assertIn("#define ATH10K_PERF_COUNTERS (ATH10K_DEBUG_LOG && ATH10K_DEBUG_LEVEL >= 3)", DEBUG)

    def test_state_fields_are_guarded(self):
        self.assertTrue(guarded(PERF, "UInt32 serviceTxCalls = 0, ceSnapshots = 0"))
        self.assertTrue(guarded(PERF, "UInt64 rxRefillClearBytes = 0;"))

    def test_hot_path_increments_are_guarded(self):
        self.assertTrue(guarded(NETWORK, "++_perf.serviceTxCalls;"))
        self.assertTrue(guarded(NETWORK, "++_perf.ceSnapshots;"))
        self.assertTrue(guarded(NETWORK, "++_perf.ceDoorbells;"))
        self.assertTrue(guarded(NETWORK, "++_perf.ceDoorbellMismatches;"))
        self.assertTrue(guarded(DEVICE, "++_perf.rxRefillBuffers;"))
        self.assertTrue(guarded(DEVICE, "++_perf.rxRefillSyncFrames;"))

    def test_properties_are_published_only_from_debug(self):
        for name in (
            "Ath10kPerfServiceTxCalls", "Ath10kPerfCESnapshots", "Ath10kPerfCEDoorbells",
            "Ath10kPerfCEDoorbellMismatches", "Ath10kPerfRxRefillBuffers",
            "Ath10kPerfRxRefillSyncFrames", "Ath10kPerfRxRefillClearBytes",
        ):
            self.assertTrue(guarded(NETWORK, f'"{name}"'), name)

    def test_doorbell_write_then_readback_semantics_preserved(self):
        # 计数必须不改变原始顺序：先写 doorbell，写成功后才回读比对。
        submit = NETWORK.split(
            "const UInt32 doorbell = Ath10k::ceBaseAddress(ce) + Ath10k::kCESrcWriteIndex;", 1
        )[1].split("return nullptr;", 1)[0]
        self.assertLess(
            submit.index("_regs.write32(doorbell, next)"),
            submit.index("doorbellWritten && _regs.read32(doorbell, value)"),
        )
        self.assertIn('if (!doorbellConfirmed || value != next)\n        return "connection-ce-doorbell";', submit)

    def test_counter_updates_never_gate_control_flow(self):
        # 计数器只做自增；不得出现在任何 return/条件分支的判断表达式里。
        for snippet in ("if (++_perf", "return _perf.", "&& ++_perf", "|| ++_perf"):
            self.assertNotIn(snippet, NETWORK)
            self.assertNotIn(snippet, DEVICE)


    def test_preexisting_sampling_is_also_debug_only(self):
        # 既有采样（RX rate、worker/RX/delivery 耗时、delivery flush、TX 唤醒）
        # 与 R09-D 计数使用同一个开关，release 既不采集也不发布。
        self.assertTrue(guarded(DEVICE, "_perf.rx.add("))
        self.assertTrue(guarded(DEVICE, "_perf.worker.add("))
        self.assertTrue(guarded(DEVICE, "Ath10k::recordRXRate("))
        self.assertTrue(guarded(NETWORK, "_perf.delivery.add("))
        self.assertTrue(guarded(NETWORK, "++_perf.rxFlushes;"))
        self.assertTrue(guarded(NETWORK, "++_perf.txWakeups;"))

    def test_sampled_properties_are_not_published_in_release(self):
        for name in (
            "Ath10kDataTxWakeups", "Ath10kRxDeliveryFlushes", "Ath10kRxDeliveryBatchMax",
            "Ath10kRxDirectBuffers", "Ath10kRxAssemblyCopies", "Ath10kRxRateValid",
            "Ath10kRxRateSamples", "Ath10kRuntimeWorkerTotalNS", "Ath10kRxDeliveryTotalNS",
        ):
            self.assertTrue(guarded(NETWORK, f'"{name}"'), name)

    def test_completion_flag_keeps_its_functional_duty(self):
        # recordRXRate 被编译掉时，Block ACK 记录仍必须提交（功能性行为不受影响）。
        self.assertIn(
            "Ath10k::recordRxBlockAck(_connection, _rxServiceScratch.firstDescriptor);", DEVICE
        )
        ack = DEVICE.index("Ath10k::recordRxBlockAck(_connection, _rxServiceScratch.firstDescriptor);")
        rate = DEVICE.index("Ath10k::recordRXRate(")
        self.assertLess(ack, rate)


class DiagnosticsGatingContract(unittest.TestCase):
    def test_switch_is_debug_only_for_kernel_builds(self):
        # release 内核构建（DEBUG_LEVEL=1）不生成任何诊断属性；host 回归测试
        # 始终开启，才能验证真实发布路径。
        self.assertIn("#define ATH10K_DIAGNOSTICS (ATH10K_DEBUG_LOG && ATH10K_DEBUG_LEVEL >= 3)", DEBUG)
        self.assertIn("#define ATH10K_DIAGNOSTICS 1", DEBUG)

    def test_only_app_visible_properties_survive_release(self):
        offenders = []
        for relative in DRIVER_SOURCES:
            for number, key in unguarded_property_publishes((ROOT / relative).read_text()):
                if key.startswith("Ath10k") and key not in RELEASE_PROPERTIES:
                    offenders.append(f"{relative}:{number} {key}")
        self.assertEqual(offenders, [], "release 构建仍会发布的非 App 属性:\n" + "\n".join(offenders))

    def test_release_path_keeps_runtime_status_and_connection_snapshot(self):
        device = DEVICE.split("void Ath10kPCIDevice::publishWMIRuntimeProperties()", 1)[1]
        release = device.split("#if !ATH10K_DIAGNOSTICS", 1)[1].split("#else", 1)[0]
        self.assertIn('setProperty("Ath10kWMIRuntimeStatus", _wmiLive.status);', release)
        self.assertIn("publishConnection();", release)

    def test_connection_publisher_keeps_app_counters_unguarded(self):
        connection = NETWORK.split("void Ath10kPCIDevice::publishConnection()", 1)[1].split("\n}", 1)[0]
        gate = connection.index("#if ATH10K_DIAGNOSTICS")
        for key in RELEASE_PROPERTIES - {"Ath10kWMIRuntimeStatus"}:
            self.assertLess(connection.index(f'"{key}"'), gate, key)

    def test_diagnostic_publishers_are_guarded(self):
        self.assertIn(
            "void Ath10kPCIDevice::publishDiagnosticProperties()\n{\n    publishWMIRuntimeProperties();\n#if ATH10K_DIAGNOSTICS",
            DEVICE,
        )
        power = (ROOT / "src/runtime/Ath10kPower.cpp").read_text()
        for needle in ('setProperty("Ath10kPowerStatus"', 'setProperty("Ath10kPMEventCount"',
                       'setProperty("Ath10kPMCurrentState"', 'setProperty("Ath10kRecoveryPowerStatus"'):
            self.assertTrue(under_switch(power, needle, "ATH10K_DIAGNOSTICS"), needle)
        for needle in ('setProperty("Ath10kRxRateValid"', 'setProperty("Ath10kDataTxWakeups"'):
            self.assertTrue(under_switch(NETWORK, needle, "ATH10K_DIAGNOSTICS"), needle)
        self.assertTrue(under_switch(DEVICE, 'setProperty("Ath10kWMIScanStatus"', "ATH10K_DIAGNOSTICS"))


if __name__ == "__main__":
    unittest.main()
