import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "app/Main.mm"
EN = ROOT / "app/en.lproj/Localizable.strings"
ZH = ROOT / "app/zh-Hans.lproj/Localizable.strings"
BUILD_SCRIPT = ROOT / "scripts/build-connectivity.sh"
SUPPLICANT = ROOT / "src/shared/Ath10kSupplicant.hpp"

PLACEHOLDER = re.compile(r"%(?:\d+\$)?[-+0-9.#]*[a-zA-Z@]")


def decode_objc(value):
    return re.sub(r"\\(.)", lambda m: {"n": "\n", '"': '"', "\\": "\\"}.get(m.group(1), m.group(1)), value)


def parse_strings(path):
    entries = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        match = re.fullmatch(r'\s*"((?:[^"\\]|\\.)*)"\s*=\s*"((?:[^"\\]|\\.)*)"\s*;\s*', line)
        if match:
            entries[decode_objc(match.group(1))] = decode_objc(match.group(2))
    return entries


class AppLocalizationTests(unittest.TestCase):
    def test_static_ui_keys_exist_in_both_languages(self):
        source = SOURCE.read_text(encoding="utf-8")
        keys = {decode_objc(m.group(1)[1:-1]) for m in re.finditer(r'L\(@("(?:[^"\\]|\\.)*")\)', source)}
        self.assertGreater(len(keys), 100)
        for path in (EN, ZH):
            entries = parse_strings(path)
            self.assertFalse(keys - entries.keys(), f"missing keys in {path}: {sorted(keys - entries.keys())}")
            self.assertGreater(len(entries), len(keys))

    def test_languages_have_identical_keys_and_placeholders(self):
        en = parse_strings(EN)
        zh = parse_strings(ZH)
        self.assertEqual(set(en), set(zh))
        for key in en:
            self.assertEqual(sorted(PLACEHOLDER.findall(key)), sorted(PLACEHOLDER.findall(zh[key])), key)

    def test_supplicant_errors_are_localized(self):
        source = SUPPLICANT.read_text(encoding="utf-8")
        errors = set(re.findall(r'fail\("([^"]+)"\)', source))
        self.assertTrue(errors)
        for path in (EN, ZH):
            entries = parse_strings(path)
            self.assertFalse(
                errors - entries.keys(), f"missing supplicant errors in {path}: {sorted(errors - entries.keys())}"
            )

    def test_bundle_declares_and_copies_localizations(self):
        script = BUILD_SCRIPT.read_text(encoding="utf-8")
        self.assertIn("<key>CFBundleDevelopmentRegion</key><string>en</string>", script)
        self.assertIn('for lproj in "$PWD"/app/*.lproj', script)
        self.assertIn('ditto "$lproj"', script)


if __name__ == "__main__":
    unittest.main()
