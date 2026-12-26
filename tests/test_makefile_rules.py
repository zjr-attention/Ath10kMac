from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MakefileRuleTests(unittest.TestCase):
    def test_cpp_translation_unit_is_first_prerequisite_for_dollar_less_than(self):
        text = (ROOT / "Makefile").read_text()
        rules = {
            "$(BUILD_DIR)/Ath10kPCIDevice.o": "src/kext/Ath10kPCIDevice.cpp",
            "$(BUILD_DIR)/Ath10kNetwork.o": "src/network/ethernet/Ath10kNetwork.cpp",
        }
        for target, source in rules.items():
            line = next(line for line in text.splitlines() if line.startswith(target + ":"))
            prerequisites = line.split(":", 1)[1].split("|", 1)[0].strip().split()
            self.assertGreater(len(prerequisites), 0)
            self.assertEqual(prerequisites[0], source)
            lines = text.splitlines()
            command = lines[lines.index(line) + 1]
            self.assertIn("-c $< -o $@", command)


if __name__ == "__main__":
    unittest.main()
