"""Guard the target-Mac OSAtomic SDK probe's safety and build-flag contract."""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class OSAtomicSDKProbeTests(unittest.TestCase):
    def test_probe_uses_project_kext_header_search_order(self):
        script = (ROOT / "scripts/verify-osatomic-sdk.sh").read_text()
        self.assertIn('"$MKSDK/Headers"', script)
        self.assertIn('"$KERNEL_HEADERS"', script)
        self.assertIn("-fapple-kext", script)
        self.assertIn("-mkernel", script)
        self.assertIn("-arch x86_64", script)
        self.assertIn("-mmacosx-version-min=11.0", script)

    def test_probe_keeps_osatomic_and_c11_objects_separate(self):
        script = (ROOT / "scripts/verify-osatomic-sdk.sh").read_text()
        self.assertIn("OSIncrementAtomic(counter)", script)
        self.assertIn("OSAddAtomic(0, counter)", script)
        self.assertIn("atomic_uint *counter", script)
        self.assertIn("os_atomic_load(counter, relaxed)", script)
        self.assertNotIn("reinterpret_cast", script)

    def test_probe_fails_closed_off_target_mac(self):
        script = (ROOT / "scripts/verify-osatomic-sdk.sh").read_text()
        self.assertIn('[[ "$(uname -s)" != "Darwin" ]]', script)
        self.assertIn("must run on the target macOS host", script)

    def test_probe_records_selected_header_paths_and_limits_claims(self):
        script = (ROOT / "scripts/verify-osatomic-sdk.sh").read_text()
        self.assertIn('"$OUT"/*-include-trace.txt', script)
        self.assertIn("libkern/OSAtomic.h", script)
        self.assertIn("machine/atomic.h", script)
        self.assertIn("compile-time API evidence only", script)


if __name__ == "__main__":
    unittest.main()
