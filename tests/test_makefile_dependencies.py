import os
import shutil
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAKEFILE = ROOT / "Makefile"


class MakefileDependencyTests(unittest.TestCase):
    def test_project_compile_rules_emit_and_include_depfiles(self):
        text = MAKEFILE.read_text(encoding="utf-8")
        self.assertRegex(text, r"(?m)^DEPFLAGS\s*=\s*-MMD\s+-MP\s*$")
        self.assertRegex(text, r"(?m)^DEPS\s*:=\s*\$\(OBJS:\.o=\.d\)\s*$")
        self.assertIn("-include $(DEPS)", text)
        compile_lines = [line for line in text.splitlines() if " -c $< -o $@" in line]
        self.assertGreaterEqual(len(compile_lines), 2)
        self.assertTrue(all("$(DEPFLAGS)" in line for line in compile_lines), compile_lines)

    @unittest.skipUnless(
        shutil.which("make") and shutil.which(os.environ.get("CXX", "clang++")), "make and a C++ compiler are required"
    )
    def test_generated_header_change_rebuilds_and_missing_header_is_make_safe(self):
        compiler = shutil.which(os.environ.get("CXX", "clang++"))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = root / "build"
            build.mkdir()
            header = root / "config.hpp"
            source = root / "main.cpp"
            header.write_text("#define CONFIG_VALUE 1\n", encoding="utf-8")
            source.write_text('#include "config.hpp"\nint main(){return CONFIG_VALUE==1?0:1;}\n', encoding="utf-8")
            makefile = root / "Makefile"
            makefile.write_text(
                "CXX := " + compiler + "\n"
                "DEPFLAGS := -MMD -MP\n"
                "OBJ := build/main.o\n"
                "DEP := build/main.d\n"
                "all: $(OBJ)\n"
                "build:\n\t@mkdir -p build\n"
                "$(OBJ): main.cpp | build\n"
                "\t$(CXX) -std=c++17 $(DEPFLAGS) -MF $(DEP) -MT $@ -c $< -o $@\n"
                "-include $(DEP)\n",
                encoding="utf-8",
            )

            def run_make(*args):
                return subprocess.run(
                    ["make", "-f", str(makefile), *args],
                    cwd=root,
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                )

            first = run_make("all")
            self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
            depfile = build / "main.d"
            obj = build / "main.o"
            self.assertTrue(depfile.is_file())
            self.assertIn("config.hpp", depfile.read_text(encoding="utf-8"))
            old_mtime = obj.stat().st_mtime_ns
            # Some filesystems quantify timestamps coarsely; a full second
            # guarantees the edited header sorts newer than the first object.
            time.sleep(1.0)
            header.write_text("#define CONFIG_VALUE 2\n", encoding="utf-8")
            second = run_make("all")
            self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
            self.assertGreater(obj.stat().st_mtime_ns, old_mtime)
            header.unlink()
            dry = run_make("-n", "all")
            self.assertEqual(dry.returncode, 0, dry.stdout + dry.stderr)
            self.assertNotIn("No rule to make target", dry.stderr)


if __name__ == "__main__":
    unittest.main()
