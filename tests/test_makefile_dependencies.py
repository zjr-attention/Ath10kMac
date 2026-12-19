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

    def test_path_variables_are_quoted_and_spaced_root_is_rejected(self):
        # R40: 工作区路径含空格时，未加引号的 rm -rf / -I / -F 会被拆成多个
        # 参数（rm 可能删错目录），因此路径必须加引号并由 make 直接拒绝空格路径。
        text = MAKEFILE.read_text(encoding="utf-8")
        self.assertIn('rm -rf "$(BUILD_DIR)"', text)
        self.assertIn('-isysroot "$(SDK)"', text)
        self.assertIn('-I"$(MKSDK)/Headers"', text)
        self.assertIn('-o "$@" $(OBJS)', text)
        self.assertIn("仓库路径包含空格", text)
        self.assertRegex(text, r"(?m)^make_space := \$\(subst ,, \)$")

    def test_generated_payload_header_is_an_explicit_prerequisite(self):
        # R37/R46: make -j 下对象不能早于 build/ 中的 payload 头生成步骤开始编译。
        text = MAKEFILE.read_text(encoding="utf-8")
        self.assertIn("PAYLOAD_HEADER := $(BUILD_DIR)/Ath10kPayload.hpp", text)
        self.assertIn("$(OBJS): $(PAYLOAD_HEADER)", text)
        self.assertNotIn("$(OBJS): src/kext/Ath10kPayload.hpp", text)
        self.assertIn('-I"$(BUILD_DIR)"', text)
        self.assertIn('-I"$(PROJ_ROOT)/src/kext"', text)

    def test_host_runner_generates_payload_before_all_dependent_compiles(self):
        # The host suite includes test_board_flow.cpp through several WMI and
        # regulatory translation units. The generated header must exist first,
        # and every such compile must search build/ regardless of include path.
        runner = (ROOT / "scripts/run-tests.sh").read_text(encoding="utf-8")
        prepare = runner.index("python3 scripts/prepare-firmware.py")
        dependent_loop = runner.index("for target in runtime_irq")
        self.assertLess(prepare, dependent_loop)
        self.assertIn('-I"$PWD/build" -Isrc/kext', runner)

    def test_maintenance_runner_generates_and_includes_payload_header(self):
        runner = (ROOT / "scripts/run-maintenance-tests.sh").read_text(encoding="utf-8")
        prepare = runner.index("python3 scripts/prepare-firmware.py")
        first_compile = runner.index('"tests/test_$test_case.cpp"')
        connection_compile = runner.index("tests/test_connection.cpp")
        self.assertLess(prepare, first_compile)
        self.assertLess(prepare, connection_compile)
        self.assertGreaterEqual(runner.count('-I"$PWD/build"'), 2)

    def test_firmware_generator_writes_atomically(self):
        # R37: 固定 .tmp 名在并发/中断下会留下半写文件；必须用唯一临时文件。
        text = (ROOT / "scripts/prepare-firmware.py").read_text(encoding="utf-8")
        self.assertIn('path = root / "build/Ath10kPayload.hpp"', text)
        self.assertNotIn('path = root / "src/kext/Ath10kPayload.hpp"', text)
        self.assertIn("tempfile.mkstemp", text)
        self.assertIn("os.replace(temporary, path)", text)
        self.assertNotIn('path.with_name(path.name + ".tmp")', text)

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
