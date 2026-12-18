import contextlib
import importlib.util
import io
import os
from pathlib import Path
import struct
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("prepare", ROOT / "scripts/prepare-firmware.py")
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)

QCA6174_BOARD_KEY = "bus=pci,vendor=168c,device=003e,subsystem-vendor=1028,subsystem-device=0310"
QCA9377_BOARD_KEY = "bus=pci,vendor=168c,device=0042,subsystem-vendor=1028,subsystem-device=1810"
QCA9377_SAMSUNG_BOARD_KEY = "bus=pci,vendor=168c,device=0042,subsystem-vendor=144d,subsystem-device=4133"


def ie(tag, data):
    return struct.pack("<II", tag, len(data)) + data + b"x" * (-len(data) % 4)


def container(magic, data):
    return magic + b"m" * (-len(magic) % 4) + data


def board_entry(key, value):
    return ie(0, ie(0, key.encode()) + ie(1, value))


class PayloadTests(unittest.TestCase):
    def test_real_inputs(self):
        entries = p.parse_board_entries((ROOT / "firmware/QCA6174/hw3.0/board-2.bin").read_bytes(), p.QCA6174_DEVICE)
        board = next(entry["data"] for entry in entries if entry["key"] == QCA6174_BOARD_KEY)
        self.assertEqual(len(board), 8124)
        parts, version = p.parse_firmware((ROOT / "firmware/QCA6174/hw3.0/firmware-6.bin").read_bytes())
        self.assertEqual(version, "WLAN.RM.4.4.1-00309-")
        self.assertEqual(len(parts[3]), 681821)
        self.assertEqual(len(parts[4]), 24429)
        self.assertTrue(p.ignore_otp_result(parts))
        self.assertFalse(p.supports_skip_clock_init(parts))
        segments, entry = p.parse_segments(parts[3])
        self.assertEqual(entry, 0xA0400)
        self.assertEqual(len(segments), 6)
        self.assertEqual(sum(s["length"] for s in segments), 681749)

    def test_board_enumeration(self):
        qca6174 = p.parse_board_entries((ROOT / "firmware/QCA6174/hw3.0/board-2.bin").read_bytes(), p.QCA6174_DEVICE)
        qca9377 = p.parse_board_entries((ROOT / "firmware/QCA9377/hw1.0/board-2.bin").read_bytes(), p.QCA9377_DEVICE)
        self.assertEqual(len(qca6174), 65)
        self.assertEqual(len(qca9377), 37)
        self.assertEqual(len({e["sha256"] for e in qca6174}), 27)
        self.assertEqual(len({e["sha256"] for e in qca9377}), 7)
        self.assertEqual(len({(e["subvendor"], e["subdevice"]) for e in qca6174}), 65)
        self.assertEqual(len({(e["subvendor"], e["subdevice"]) for e in qca9377}), 37)
        self.assertFalse(any("variant=" in e["key"] for e in qca6174 + qca9377))
        self.assertTrue(all(len(e["data"]) == p.BOARD_SIZE for e in qca6174 + qca9377))
        by_key = {e["key"]: e for e in qca6174 + qca9377}
        self.assertEqual(
            by_key[QCA6174_BOARD_KEY]["sha256"], "7b01edabe0fc9071abe4d20c7f336fc5e4dc6e2ed4803df54487eef155b16862"
        )
        self.assertEqual(
            by_key[QCA9377_BOARD_KEY]["sha256"], "b2713b77c725b0ff81af75c85c3aeba97885d0f40174f715b1e39d5a9d50f4e7"
        )
        self.assertEqual(
            by_key[QCA9377_SAMSUNG_BOARD_KEY]["sha256"],
            "cb4aa4796ed742722925d82eab92a85d9c400dda05e6f878b492264454b1b81d",
        )

    def test_board_payload_dedupe(self):
        data = container(
            p.BOARD_MAGIC,
            board_entry("bus=pci,vendor=168c,device=0042,subsystem-vendor=1111,subsystem-device=2222", b"a" * 8124)
            + board_entry("bus=pci,vendor=168c,device=0042,subsystem-vendor=3333,subsystem-device=4444", b"a" * 8124),
        )
        entries = p.parse_board_entries(data, p.QCA9377_DEVICE)
        unique = p.dedupe_board_entries(entries)
        self.assertEqual(len(entries), 2)
        self.assertEqual(len(unique), 1)
        self.assertEqual(entries[0]["board_index"], entries[1]["board_index"])

    def test_generated_profiles(self):
        text, report = p.build_outputs(ROOT)
        self.assertEqual(report["profiles"], 102)
        self.assertEqual(report["unique_boards"], 34)
        self.assertEqual(len(report["boards"]), 102)
        chips = {chip["profile"]: chip for chip in report["chips"]}
        self.assertEqual(chips["QCA6174/hw3.2"]["board_keys"], 65)
        self.assertEqual(chips["QCA6174/hw3.2"]["unique_boards"], 27)
        self.assertEqual(chips["QCA9377/hw1.1"]["board_keys"], 37)
        self.assertEqual(chips["QCA9377/hw1.1"]["unique_boards"], 7)
        self.assertIn("namespace Ath10kPayload {", text)
        self.assertIn("namespace Ath10kPayload9377 {", text)
        self.assertNotIn("Ath10kPayload9377Samsung", text)
        self.assertEqual(text.count("board-api2-exact"), 102)
        boards = {(board["profile"], board["key"]): board for board in report["boards"]}
        self.assertEqual(
            boards[("QCA9377/hw1.1", QCA9377_BOARD_KEY)]["sha256"],
            "b2713b77c725b0ff81af75c85c3aeba97885d0f40174f715b1e39d5a9d50f4e7",
        )
        self.assertEqual(
            boards[("QCA9377/hw1.1", QCA9377_SAMSUNG_BOARD_KEY)]["sha256"],
            "cb4aa4796ed742722925d82eab92a85d9c400dda05e6f878b492264454b1b81d",
        )
        self.assertEqual(
            boards[("QCA6174/hw3.2", QCA6174_BOARD_KEY)]["sha256"],
            "7b01edabe0fc9071abe4d20c7f336fc5e4dc6e2ed4803df54487eef155b16862",
        )

    def test_prepare_writes_build_location(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            os.symlink(ROOT / "firmware", root / "firmware", target_is_directory=True)
            with contextlib.redirect_stdout(io.StringIO()):
                p.prepare(root)
            header = root / "build/Ath10kPayload.hpp"
            self.assertTrue(header.is_file())
            self.assertFalse((root / "src/kext/Ath10kPayload.hpp").exists())
            self.assertTrue((root / "build/firmware-report.json").is_file())
            expected, _ = p.build_outputs(ROOT)
            self.assertEqual(header.read_text(encoding="utf-8"), expected)

    def test_board_enumeration_rejects_bad_containers(self):
        bad = [
            b"corrupt",
            container(p.BOARD_MAGIC, board_entry(QCA9377_BOARD_KEY, b"a" * 8124) * 2),
            container(p.BOARD_MAGIC, board_entry(QCA9377_BOARD_KEY, b"a" * 8000)),
        ]
        for data in bad:
            with self.subTest(size=len(data)), self.assertRaises(ValueError):
                p.parse_board_entries(data, p.QCA9377_DEVICE)
        foreign = container(
            p.BOARD_MAGIC,
            board_entry("bus=pci,vendor=17cb,device=0042,subsystem-vendor=17aa,subsystem-device=0901", b"a" * 8124),
        )
        with self.assertRaises(ValueError):
            p.parse_board_entries(foreign, p.QCA9377_DEVICE)
        variant = container(p.BOARD_MAGIC, board_entry(QCA9377_BOARD_KEY + ",variant=test", b"a" * 8124))
        with self.assertRaises(ValueError):
            p.parse_board_entries(variant, p.QCA9377_DEVICE)

    def test_segmented_image_validation(self):
        header = struct.pack("<II", 0x544D4753, 0)
        segment = struct.pack("<II", 0x500000, 5) + b"abcde"
        entry = struct.pack("<II", 0x500000, 0xFFFFFFFD)
        done = struct.pack("<II", 0, 0xFFFFFFFF)
        self.assertEqual(p.parse_segments(header + segment + entry + done)[0][0]["length"], 5)
        invalid = [
            b"",
            header + segment,
            header + segment + done,
            header + segment + entry + done + b"x",
            header + segment + entry + entry + done,
            header + struct.pack("<II", 0x500000, 0xFFFFFFFC),
            header + struct.pack("<II", 0x500000, 1000) + b"abc",
            header + segment + segment + entry + done,
            header + struct.pack("<II", 0xFFFFFFFC, 5) + b"abcde" + entry + done,
            header + struct.pack("<II", 0x400800, 5) + b"abcde" + entry + done,
            header + segment + struct.pack("<II", 0x600000, 0xFFFFFFFD) + done,
        ]
        for data in invalid:
            with self.subTest(size=len(data)), self.assertRaises(ValueError):
                p.parse_segments(data)

    def test_otp_feature_bit(self):
        self.assertFalse(p.ignore_otp_result({}))
        self.assertFalse(p.ignore_otp_result({2: b""}))
        self.assertFalse(p.ignore_otp_result({2: b"\x40\x80"}))
        self.assertTrue(p.ignore_otp_result({2: b"\x80"}))

    def test_skip_clock_feature_bit(self):
        for value in (b"", b"\x02", b"\xc0\x10"):
            self.assertFalse(p.supports_skip_clock_init({2: value}))
        self.assertFalse(p.supports_skip_clock_init({}))
        self.assertTrue(p.supports_skip_clock_init({2: b"\xc0\x12"}))

    def test_variant_keys_excluded(self):
        data = container(
            p.BOARD_MAGIC,
            board_entry(QCA6174_BOARD_KEY + ",variant=other", b"b" * 8124)
            + board_entry(QCA6174_BOARD_KEY, b"a" * 8124),
        )
        entries = p.parse_board_entries(data, p.QCA6174_DEVICE)
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0]["key"], QCA6174_BOARD_KEY)
        self.assertEqual(entries[0]["data"], b"a" * 8124)

    def test_missing_duplicate_wrong_size(self):
        entries = [
            board_entry("bus=pci,vendor=168c,device=003e,subsystem-vendor=1111,subsystem-device=2222", b"a" * 8124),
            board_entry(QCA9377_BOARD_KEY, b"a" * 8124) * 2,
            board_entry(QCA9377_BOARD_KEY, b"a" * 8123),
        ]
        for entry in entries:
            with self.subTest(size=len(entry)), self.assertRaises(ValueError):
                p.parse_board_entries(container(p.BOARD_MAGIC, entry), p.QCA9377_DEVICE)

    def test_truncated_and_hostile_lengths(self):
        for data in (
            b"",
            p.BOARD_MAGIC,
            container(p.BOARD_MAGIC, b"a"),
            container(p.BOARD_MAGIC, struct.pack("<II", 0, 0xFFFFFFFF)),
            container(p.BOARD_MAGIC, ie(0, struct.pack("<II", 1, 8000))),
        ):
            with self.subTest(data=data[:25]), self.assertRaises(ValueError):
                p.parse_board_entries(data, p.QCA9377_DEVICE)

    def test_firmware_rejects_missing_duplicate_codeswap_wrong_ops(self):
        good = (
            ie(0, b"version")
            + ie(3, b"firmware")
            + ie(4, b"otp")
            + ie(5, struct.pack("<I", 4))
            + ie(6, struct.pack("<I", 3))
        )
        for body in (
            good + ie(3, b"second"),
            good + ie(7, b"swap"),
            ie(0, b"version"),
            good.replace(struct.pack("<I", 4), struct.pack("<I", 9)),
        ):
            with self.subTest(size=len(body)), self.assertRaises(ValueError):
                p.parse_firmware(container(p.FW_MAGIC, body))


if __name__ == "__main__":
    unittest.main()
