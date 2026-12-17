#!/usr/bin/env python3
"""Validate ath10k containers and generate per-board embedded profiles.

Formats: Linux v6.12 ath10k/hw.h and core.c. No network or device access.
Every exact API2 board entry for the supported chips is enumerated, identical
board payloads are stored once, and firmware/OTP data is shared per chip.
Only src/kext/Ath10kPayload.hpp is written; no prepared/ directory is needed.
"""
import argparse
import hashlib
import os
import json
import re
from pathlib import Path
import struct
import sys
import tempfile

BOARD_MAGIC = b"QCA-ATH10K-BOARD\0"
FW_MAGIC = b"QCA-ATH10K\0"
BOARD_SIZE = 8124

QCA6174_DEVICE = "003e"
QCA9377_DEVICE = "0042"

BOARD_KEY_RE = re.compile(
    r"^bus=pci,vendor=168c,device=(?P<device>[0-9a-f]{4}),"
    r"subsystem-vendor=(?P<subvendor>[0-9a-f]{4}),"
    r"subsystem-device=(?P<subdevice>[0-9a-f]{4})$",
    re.IGNORECASE,
)

CHIPS = (
    {
        "folder": "firmware/QCA6174/hw3.0",
        "namespace": "Ath10kPayload",
        "device": QCA6174_DEVICE,
        "chip": 10,
        "profile": "QCA6174/hw3.2",
        "target": "0x05030000u",
        "firmware_sha256": "04d3bad5efa3f9fbe3ba53fd3e25fa9b0585ed227eea8111303b4e08861f979d",
        "board_container_sha256": "66e83dde1c9af535df1fcd17c72971a96a263357300e921b358d35a353227d60",
    },
    {
        "folder": "firmware/QCA9377/hw1.0",
        "namespace": "Ath10kPayload9377",
        "device": QCA9377_DEVICE,
        "chip": 1,
        "profile": "QCA9377/hw1.1",
        "target": "0x05020001u",
        "firmware_sha256": "8f8b002fccfe81d42238f27dd1f56d189604f180bd4772c7c8e75ae1fef16f01",
        "board_container_sha256": "0fdcc7838f478da81704de88f7b33e28862110c6d5decf7818543f8e37e6cd98",
    },
)


def ies(data, magic=None):
    pos = 0
    if magic is not None:
        if not data.startswith(magic):
            raise ValueError("incorrect container magic")
        pos = (len(magic) + 3) & ~3
        if len(data) < pos:
            raise ValueError("truncated magic padding")
    while pos < len(data):
        if len(data) - pos < 8:
            raise ValueError("truncated IE header")
        tag, size = struct.unpack_from("<II", data, pos)
        pos += 8
        padded = (size + 3) & ~3
        if padded > len(data) - pos:
            raise ValueError("IE length exceeds container")
        yield tag, data[pos : pos + size]
        pos += padded


def parse_board_entries(data, device):
    """Return every exact base API2 key for one PCI device, sorted by ID.

    variant= entries are deliberately excluded: the base key is the reviewed
    calibration entry, while variants require DMI/board-id matching that this
    milestone does not implement.
    """
    entries = []
    seen_keys = set()
    seen_pairs = set()
    for tag, block in ies(data, BOARD_MAGIC):
        if tag != 0:
            continue
        names = []
        for subtag, value in ies(block):
            if subtag == 0:
                names.append(value)
            elif subtag == 1:
                for name in names:
                    try:
                        key = name.decode("ascii")
                    except UnicodeDecodeError as error:
                        raise ValueError("board key is not ASCII") from error
                    match = BOARD_KEY_RE.match(key)
                    if not match or match.group("device").lower() != device.lower():
                        continue
                    if len(value) != BOARD_SIZE:
                        raise ValueError(f"unsupported board size for {key}: {len(value)}")
                    normalized = key.lower()
                    if normalized in seen_keys:
                        raise ValueError(f"duplicate board key: {key}")
                    pair = (int(match.group("subvendor"), 16), int(match.group("subdevice"), 16))
                    if pair in seen_pairs:
                        raise ValueError(f"duplicate board subsystem: {key}")
                    seen_keys.add(normalized)
                    seen_pairs.add(pair)
                    entries.append(
                        {
                            "key": key,
                            "subvendor": pair[0],
                            "subdevice": pair[1],
                            "data": value,
                            "sha256": sha(value),
                        }
                    )
                names = []
    if not entries:
        raise ValueError(f"no exact API2 board entries for device {device}")
    entries.sort(key=lambda entry: (entry["subvendor"], entry["subdevice"], entry["key"]))
    return entries


def dedupe_board_entries(entries):
    """Assign a board_index per unique payload; entries keep their own key."""
    indexes = {}
    unique = []
    for entry in entries:
        index = indexes.get(entry["sha256"])
        if index is None:
            index = len(unique)
            indexes[entry["sha256"]] = index
            unique.append(
                {
                    "index": index,
                    "sha256": entry["sha256"],
                    "data": entry["data"],
                }
            )
        entry["board_index"] = index
    return unique


def parse_firmware(data):
    parts = {}
    for tag, value in ies(data, FW_MAGIC):
        if tag in parts:
            raise ValueError(f"duplicate firmware IE {tag}")
        parts[tag] = value
    for tag in (0, 3, 4, 5, 6):
        if not parts.get(tag):
            raise ValueError(f"missing/empty firmware IE {tag}")
    for tag in (5, 6):
        if len(parts[tag]) != 4:
            raise ValueError(f"bad operation-version size for IE {tag}")
    wmi, htt = (struct.unpack("<I", parts[tag])[0] for tag in (5, 6))
    if (wmi, htt) != (4, 3):
        raise ValueError("expected TLV WMI=4 / HTT=3")
    if 7 in parts:
        raise ValueError("code-swap firmware is not supported in this milestone")
    version = parts[0].rstrip(b"\0").decode("ascii")
    if not version or any(ord(c) < 32 or ord(c) > 126 for c in version):
        raise ValueError("invalid firmware version string")
    return parts, version


def sha(data):
    return hashlib.sha256(data).hexdigest()


def ignore_otp_result(parts):
    # Linux v6.12 core.h: ATH10K_FW_FEATURE_IGNORE_OTP_RESULT = 7.
    features = parts.get(2, b"")
    return bool(features and (features[0] & 0x80))


def supports_skip_clock_init(parts):
    # Linux v6.12 core.h: ATH10K_FW_FEATURE_SUPPORTS_SKIP_CLOCK_INIT = 9.
    features = parts.get(2, b"")
    return len(features) > 1 and bool(features[1] & 0x02)


def parse_segments(image):
    """Uncompressed SGMT image, with data + one BEGINADDR + terminal DONE.

    Linux bmi.h/hw.c define this envelope. EXEC/BDDATA are deliberately
    rejected: this milestone downloads code without executing WLAN firmware.
    Offsets refer to the original image (metadata is not sent as raw RAM).
    """
    if len(image) < 8 or len(image) > 2 * 1024 * 1024:
        raise ValueError("unsupported SGMT image size")
    if struct.unpack_from("<II", image) != (0x544D4753, 0):
        raise ValueError("expected uncompressed SGMT firmware image")
    pos, entry, segments = 8, None, []
    while pos < len(image):
        if len(image) - pos < 8:
            raise ValueError("truncated SGMT metadata")
        address, size = struct.unpack_from("<II", image, pos)
        pos += 8
        if size == 0xFFFFFFFF:
            if pos != len(image) or entry is None or not segments:
                raise ValueError("invalid SGMT end / missing entry point")
            if not any(s["address"] <= entry < s["address"] + s["length"] for s in segments):
                raise ValueError("SGMT entry point is outside data segments")
            return segments, entry
        if size == 0xFFFFFFFD:
            if entry is not None or (address & 3):
                raise ValueError("duplicate/unaligned SGMT entry point")
            entry = address
            continue
        if size & 0x80000000:
            raise ValueError("unsupported SGMT EXEC/BDDATA/metadata")
        if entry is not None or size == 0 or size > len(image) - pos:
            raise ValueError("invalid SGMT data length/order")
        # Rounded-up tail reads must also fit the target's 32-bit address space.
        if address & 3 or address + ((size + 3) & ~3) > 0x100000000:
            raise ValueError("invalid SGMT target address range")
        if len(segments) >= 64:
            raise ValueError("too many SGMT segments")
        if any(address < s["address"] + s["length"] and s["address"] < address + size for s in segments):
            raise ValueError("overlapping SGMT segments cannot be verified independently")
        # Protect the boot configuration and board area used by this milestone.
        if address < 0x404000 and address + size > 0x400800:
            raise ValueError("SGMT data overlaps Host Interest / board RAM")
        segments.append({"address": address, "offset": pos, "length": size})
        pos += size
    raise ValueError("SGMT DONE marker missing")


def append_bytes(lines, data):
    for pos in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{x:02x}" for x in data[pos : pos + 16]) + ",")


def profile_line(spec):
    ns = spec["namespace"]
    return (
        f'    {{{spec["device"]}, 0x{spec["subvendor"]:04x}, 0x{spec["subdevice"]:04x}, '
        f'{spec["chip"]}, {spec["target"]}, true, '
        f'{ns}::{spec["key_const"]}, "board-api2-exact", {ns}::{spec["sha_const"]}, '
        f'{ns}::{spec["board_const"]}, {BOARD_SIZE}u, '
        f"{ns}::kFirmwareVersion, {ns}::kFirmwareSize, {ns}::kFirmwareSHA256, {ns}::kFirmware, "
        f"{ns}::kOTPSize, {ns}::kOTPSHA256, {ns}::kOTP, "
        f"{ns}::kOTPIgnoreResult, {ns}::kSupportsSkipClockInit, "
        f"{ns}::kFirmwareSegments, {ns}::kFirmwareSegmentCount, "
        f"{ns}::kFirmwareSegmentDataBytes, {ns}::kFirmwareEntryAddress}},"
    )


def build_chip(root, cfg):
    folder = root / cfg["folder"]
    board_container = (folder / "board-2.bin").read_bytes()
    fw_container = (folder / "firmware-6.bin").read_bytes()
    if sha(board_container) != cfg["board_container_sha256"]:
        raise ValueError(f"{cfg['profile']} board container does not match the reviewed profile")
    if sha(fw_container) != cfg["firmware_sha256"]:
        raise ValueError(f"{cfg['profile']} firmware does not match the reviewed profile")

    parts, version = parse_firmware(fw_container)
    segments, entry = parse_segments(parts[3])
    entries = parse_board_entries(board_container, cfg["device"])
    unique_boards = dedupe_board_entries(entries)

    ns = cfg["namespace"]
    lines = [
        f"namespace {ns} {{",
        f"static constexpr char kFirmwareVersion[] = {json.dumps(version)};",
        f"static constexpr UInt32 kFirmwareSize = {len(parts[3])};",
        f"static constexpr char kFirmwareSHA256[] = {json.dumps(sha(parts[3]))};",
        f"static constexpr UInt32 kOTPSize = {len(parts[4])};",
        f"static constexpr char kOTPSHA256[] = {json.dumps(sha(parts[4]))};",
        f"static constexpr bool kOTPIgnoreResult = {str(ignore_otp_result(parts)).lower()};",
        f"static constexpr bool kSupportsSkipClockInit = {str(supports_skip_clock_init(parts)).lower()};",
        "static constexpr UInt8 kFirmware[] = {",
    ]
    append_bytes(lines, parts[3])
    lines += [
        "};",
        f'static_assert(sizeof(kFirmware) == kFirmwareSize, "{cfg["profile"]} WLAN payload size");',
        "static constexpr UInt8 kOTP[] = {",
    ]
    append_bytes(lines, parts[4])
    lines += [
        "};",
        f'static_assert(sizeof(kOTP) == kOTPSize, "{cfg["profile"]} OTP payload size");',
        "static constexpr Ath10kPayload::FirmwareSegment kFirmwareSegments[] = {",
    ]
    for segment in segments:
        lines.append(f"    {{0x{segment['address']:08x}u, {segment['offset']}u, {segment['length']}u}},")
    lines += [
        "};",
        f"static constexpr UInt32 kFirmwareSegmentCount = {len(segments)};",
        f"static constexpr UInt32 kFirmwareSegmentDataBytes = {sum(s['length'] for s in segments)};",
        f"static constexpr UInt32 kFirmwareEntryAddress = 0x{entry:08x}u;",
    ]
    for board in unique_boards:
        index = board["index"]
        lines.append(f"static constexpr UInt8 kBoard{index}[] = {{")
        append_bytes(lines, board["data"])
        lines += [
            "};",
            f'static_assert(sizeof(kBoard{index}) == {BOARD_SIZE}, "{cfg["profile"]} board size");',
            f"static constexpr char kBoardSHA{index}[] = {json.dumps(board['sha256'])};",
        ]
    for index, entry_value in enumerate(entries):
        lines.append(f"static constexpr char kBoardKey{index}[] = {json.dumps(entry_value['key'])};")
    lines += ["}", ""]

    specs = []
    for index, entry_value in enumerate(entries):
        specs.append(
            {
                "namespace": ns,
                "device": f"0x{cfg['device']}",
                "subvendor": entry_value["subvendor"],
                "subdevice": entry_value["subdevice"],
                "chip": cfg["chip"],
                "target": cfg["target"],
                "profile": cfg["profile"],
                "key": entry_value["key"],
                "sha256": entry_value["sha256"],
                "board_index": entry_value["board_index"],
                "key_const": f"kBoardKey{index}",
                "sha_const": f"kBoardSHA{entry_value['board_index']}",
                "board_const": f"kBoard{entry_value['board_index']}",
            }
        )

    chip_report = {
        "profile": cfg["profile"],
        "device": f"0x{cfg['device']}",
        "chip": cfg["chip"],
        "firmware_version": version,
        "firmware_bytes": len(parts[3]),
        "otp_bytes": len(parts[4]),
        "segments": len(segments),
        "board_keys": len(entries),
        "unique_boards": len(unique_boards),
    }
    return lines, specs, chip_report


def build_outputs(root):
    header = [
        "// Generated by scripts/prepare-firmware.py. Do not edit.",
        "#pragma once",
        '#include "Ath10kPayloadProfile.hpp"',
    ]
    specs = []
    chips = []
    for cfg in CHIPS:
        lines, chip_specs, chip_report = build_chip(root, cfg)
        header.extend(lines)
        specs.extend(chip_specs)
        chips.append(chip_report)

    header += [
        "namespace Ath10kPayload {",
        "static constexpr Profile kProfiles[] = {",
    ]
    header.extend(profile_line(spec) for spec in specs)
    header += [
        "};",
        "static constexpr Profile kUnavailable = {};",
        "const Profile &selectProfile(UInt16 vendor, UInt16 device, UInt16 subvendor, UInt16 subdevice, UInt8 chip) {",
        "    if (vendor == 0x168c) for (const auto &p : kProfiles)",
        "        if (p.device == device && p.subvendor == subvendor && p.subdevice == subdevice && p.chip == chip) return p;",
        "    return kUnavailable;",
        "}",
        "}",
    ]

    boards = []
    for spec in specs:
        boards.append(
            {
                "profile": spec["profile"],
                "key": spec["key"],
                "subvendor": f"0x{spec['subvendor']:04x}",
                "subdevice": f"0x{spec['subdevice']:04x}",
                "sha256": spec["sha256"],
                "board_index": spec["board_index"],
            }
        )
    report = {
        "profiles": len(specs),
        "unique_boards": sum(chip["unique_boards"] for chip in chips),
        "chips": chips,
        "boards": boards,
    }
    return "\n".join(header) + "\n", report


def prepare(root):
    text, report = build_outputs(root)
    path = root / "src/kext/Ath10kPayload.hpp"
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        # 唯一临时文件 + os.replace：并发或中断的生成不会互相覆盖，也不会
        # 留下固定名字的半写文件（.tmp 已加入 .gitignore）。
        fd, temporary = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=path.parent)
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as out:
                out.write(text)
                out.flush()
                os.fsync(out.fileno())
            os.replace(temporary, path)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)
    report_path = root / "build/firmware-report.json"
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    for chip in report["chips"]:
        print(
            f"Prepared {chip['profile']}: {chip['board_keys']} board keys, "
            f"{chip['unique_boards']} unique payloads; firmware {chip['firmware_version']}; "
            f"OTP {chip['otp_bytes']} bytes"
        )
    print(f"Embedded profiles: {report['profiles']}; unique boards: {report['unique_boards']}; " f"header: {path}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    try:
        prepare(args.root)
    except (OSError, ValueError) as error:
        print(f"Payload preparation FAILED: {error}", file=sys.stderr)
        sys.exit(1)
