import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
NETWORK = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
PERF = (ROOT / "src/kext/Ath10kPerformance.hpp").read_text()
DEBUG = (ROOT / "src/kext/Ath10kDebug.hpp").read_text()


def under_switch(source: str, needle: str, switch: str) -> bool:
    stack = []
    for line in source.split("\n"):
        stripped = line.strip()
        if stripped.startswith("#if"):
            stack.append(stripped[3:])
        elif stripped.startswith("#endif"):
            if stack:
                stack.pop()
        elif stripped.startswith(("#else", "#elif")) and stack:
            stack[-1] = "!(" + stack[-1] + ")"
        if needle in line and any(switch in frame for frame in stack):
            return True
    return False


def region(source: str, start: str, end: str) -> str:
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


class RXCopySyncAccountingContract(unittest.TestCase):
    """P1-07：copy/sync 计数必须分阶段、只在诊断构建存在，且不得影响生产语义。"""

    def test_counters_exist_only_in_diagnostic_builds(self):
        self.assertIn("#define ATH10K_PERF_COUNTERS (ATH10K_DEBUG_LOG && ATH10K_DEBUG_LEVEL >= 3)", DEBUG)
        for field in (
            "rxAssemblyCopyCalls = 0, rxFrameCopies = 0, rxMbufCopies = 0",
            "rxAssemblyCopyBytes = 0, rxFrameCopyBytes = 0, rxMbufCopyBytes = 0",
            "rxPayloadSyncs = 0, rxRingSyncs = 0, rxIndexSyncs = 0",
        ):
            self.assertTrue(under_switch(PERF, field, "ATH10K_PERF_COUNTERS"), field)

    def test_hot_path_increments_are_guarded(self):
        for source, needle in (
            (DEVICE, "++_perf.rxPayloadSyncs;"),
            (DEVICE, "_perf.rxPayloadSyncBytes += Ath10k::kHTTRxBufferBytes;"),
            (DEVICE, "_perf.rxPayloadSyncBytes += Ath10k::kHTTRxChunkBytes;"),
            (DEVICE, "++_perf.rxAssemblyCopyCalls;"),
            (DEVICE, "++_perf.rxRingSyncs;"),
            (DEVICE, "++_perf.rxIndexSyncs;"),
            (NETWORK, "_perf.rxFrameCopies += _rxBatch.count - stagedFrames;"),
            (NETWORK, "_perf.rxFrameCopyBytes += _rxBatch.used - stagedBytes;"),
            (NETWORK, "++_perf.rxMbufCopies;"),
        ):
            self.assertTrue(under_switch(source, needle, "ATH10K_PERF_COUNTERS"), needle)

    def test_payload_sync_is_counted_once_per_dma_sync(self):
        buffer_data = region(DEVICE, "auto bufferData = [&](UInt16 id)", "while (logical < kServiceBuffers")
        # 两条取得 CPU 视图的路径（迁移后的独立映射、仍留在 chunk 中的池）都要计数。
        self.assertEqual(buffer_data.count("syncFromDevice()"), 2)
        self.assertEqual(buffer_data.count("++_perf.rxPayloadSyncs;"), 2)
        # chunk 同步的真实代价是整个 64 KiB chunk，必须如实计入字节数。
        self.assertIn("_perf.rxPayloadSyncBytes += Ath10k::kHTTRxChunkBytes;", buffer_data)

    def test_assembly_copy_counts_the_actual_bcopy_size(self):
        assembly = region(DEVICE, "const UInt32 available = fragments * Ath10k::kHTTRxBufferBytes;", "// Peer, sequence and TID")
        bcopy = assembly.index("bcopy(data, _rxAssembly + part * Ath10k::kHTTRxBufferBytes, copyBytes);")
        counted = assembly.index("_perf.rxAssemblyCopyBytes += copyBytes;")
        self.assertLess(bcopy, counted)
        # 计数必须跟随实际 bcopy 长度，而不是固定 2 KiB。
        self.assertNotIn("_perf.rxAssemblyCopyBytes += Ath10k::kHTTRxBufferBytes;", DEVICE)

    def test_first_fragment_is_not_re_synced(self):
        assembly = region(DEVICE, "const UInt32 available = fragments * Ath10k::kHTTRxBufferBytes;", "// Peer, sequence and TID")
        first_part = assembly.index("const UInt8 *firstPart = _rxServiceData[base];")
        reassigned = assembly.index("assembled = _rxAssembly;")
        reuse = assembly.index("part ? bufferData(ids[base + part]) : firstPart")
        self.assertLess(first_part, reassigned)
        self.assertLess(reassigned, reuse)
        # 若再次走 bufferData(part 0)，同一 2 KiB Buffer 会被重复 syncFromDevice。
        self.assertNotIn("bufferData(ids[base])", assembly)

    def test_tail_trim_is_bounded_and_skips_raw_paths(self):
        # 裁剪逻辑集中在 Ath10k::rxAssemblyPartBytes()，便于回归测量与审计。
        setup = (ROOT / "src/kext/Ath10kRxSetup.hpp").read_text()
        helper = region(setup, "inline UInt32 rxAssemblyPartBytes(", "\ninline void rxAddressIndexClear")
        self.assertIn("if (!part || status == 1 || !indicated)", helper)
        self.assertIn("if (partStart >= needed)", helper)
        self.assertIn("if (copyBytes > available - partStart)", helper)
        assembly = region(DEVICE, "const UInt32 available = fragments * Ath10k::kHTTRxBufferBytes;", "// Peer, sequence and TID")
        self.assertIn("Ath10k::rxAssemblyPartBytes(part, statuses[n], lengths[n], available)", assembly)
        # 复制量为 0 时连 DMA sync 都不做。
        self.assertIn("if (copyBytes) {", assembly)

    def test_delivery_copy_is_measured_where_it_happens(self):
        # mbuf_copyback 是交付路径唯一的 mbuf 复制点，计数必须紧邻它。
        release = region(NETWORK, "void Ath10kPCIDevice::releaseRXFrames(", "\nvoid Ath10kPCIDevice::")
        copy = release.index("mbuf_copyback(packet, 0, length, frame, MBUF_DONTWAIT)")
        counted = release.index("_perf.rxMbufCopyBytes += length;")
        self.assertLess(copy, counted)

    def test_counters_are_published_only_behind_the_diagnostic_switch(self):
        for name in (
            "Ath10kPerfRxAssemblyCopyCalls",
            "Ath10kPerfRxAssemblyCopyBytes",
            "Ath10kPerfRxFrameCopies",
            "Ath10kPerfRxFrameCopyBytes",
            "Ath10kPerfRxMbufCopies",
            "Ath10kPerfRxMbufCopyBytes",
            "Ath10kPerfRxPayloadSyncs",
            "Ath10kPerfRxPayloadSyncBytes",
            "Ath10kPerfRxRingSyncs",
            "Ath10kPerfRxIndexSyncs",
        ):
            line = f'setProperty("{name}"'
            self.assertIn(line, NETWORK)
            self.assertTrue(under_switch(NETWORK, line, "ATH10K_PERF_COUNTERS"), name)


if __name__ == "__main__":
    unittest.main()
