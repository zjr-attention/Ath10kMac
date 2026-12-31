import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RX = (ROOT / "src/kext/Ath10kRxSetup.hpp").read_text()
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()


def body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


class RXAddressIndexContractTests(unittest.TestCase):
    def test_parser_uses_the_reverse_index_instead_of_a_linear_scan(self):
        parse = body(RX, "inline const char *parseHTTSetup(")
        self.assertIn("rxBufferIdForAddress(state, address, id)", parse)
        self.assertNotIn("for (; id < kHTTRxPosted; ++id)", parse)
        # 重复地址用位图判定，避免 256 项的 O(n^2) 扫描。
        self.assertIn("addressSeen[(kHTTRxPosted + 7) / 8]", parse)
        self.assertIn("return \"htt-paddr-duplicate\";", parse)

    def test_lookup_is_bounded_and_confirms_the_exact_mapping(self):
        lookup = body(RX, "inline bool rxBufferIdForAddress(")
        self.assertIn("kRxAddressProbeLimit", lookup)
        self.assertIn("state.addresses[candidate] != address", lookup)
        self.assertIn("paddrAddressLookupFallbacks", lookup)
        self.assertIn("paddrAddressLookupMisses", lookup)
        # 命中后必须回写 id，未命中不得修改 id。
        self.assertIn("id = candidate", lookup)

    def test_index_is_rebuilt_at_a_hard_load_limit(self):
        insert = body(RX, "inline void rxAddressIndexInsert(RxSetupState &state, UInt32 id)")
        self.assertIn("kRxAddressLoadLimit", insert)
        self.assertIn("rxAddressIndexRebuild(state)", insert)
        rebuild = body(RX, "inline void rxAddressIndexRebuild(RxSetupState &state)")
        self.assertIn("rxAddressIndexClear(state)", rebuild)
        self.assertIn("for (UInt32 id = 0; id < kHTTRxPosted; ++id)", rebuild)
        raw = body(RX, "inline void rxAddressIndexInsertRaw(RxSetupState &state, UInt32 id)")
        self.assertIn("addresses[id]", raw)
        self.assertIn("addressIndex[slot] = static_cast<UInt16>(id + 1)", raw)

    def test_every_production_address_write_updates_the_index(self):
        # addresses[] 是索引的唯一事实来源：任何写入都必须紧跟一次插入，
        # 否则合法 RX 会被判成未知地址。
        lines = DEVICE.splitlines()
        writes = 0
        for index, line in enumerate(lines):
            if not re.search(r"\bs\.addresses\[.+\]\s*=[^=]", line):
                continue
            writes += 1
            window = "\n".join(lines[index:index + 4])
            self.assertIn(
                "rxAddressIndexInsert(",
                window,
                f"address write at line {index + 1} does not update the reverse index",
            )
        self.assertEqual(writes, 2, "expected the pool fill and the refill commit to be the only address writers")
        fill = body(DEVICE, "const char *Ath10kPCIDevice::serviceRxSetup(")
        self.assertIn("Ath10k::rxAddressIndexClear(s)", fill)
        self.assertIn("Ath10k::rxAddressIndexInsert(s, i)", fill)
        refill = DEVICE[DEVICE.index("s.addresses[ids[n]] = ") :]
        self.assertLess(
            refill.index("s.addresses[ids[n]] = "),
            refill.index("Ath10k::rxAddressIndexInsert(s, ids[n])"),
        )

    def test_chunk_arithmetic_is_explicitly_rejected_as_insufficient(self):
        # 迁移到独立映射后地址不再与 chunk 基址保持算术关系，注释必须写明原因，
        # 防止后续有人把索引换回 address - chunkBase 推算。
        self.assertIn("地址不再与 chunk", RX)
        self.assertIn("kRxAddressSlots >= 4 * kHTTRxPosted", RX)
        self.assertIn("kRxAddressProbeLimit < kRxAddressSlots", RX)


if __name__ == "__main__":
    unittest.main()
