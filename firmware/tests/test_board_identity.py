"""Cross-check CMake's CTG1 descriptor against the Swift receiver convention."""

import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BoardIdentity(unittest.TestCase):
    def descriptor(self, *boards, production="", opened="", lab="", success=True):
        with tempfile.TemporaryDirectory() as work:
            script = Path(work) / "descriptor.cmake"
            script.write_text(
                'set(firmware_version "0.7.1")\n'
                'include(board_identity.cmake)\n'
                'message("IDENTITY=${PROJECT_VER}")\n'
            )
            profiles = ["sdkconfig.defaults", *[f"boards/{name}.defaults" for name in boards]]
            result = subprocess.run(
                ["cmake", f"-DSDKCONFIG_DEFAULTS={';'.join(profiles)}",
                 f"-DLP_PRODUCTION_BOARD={production}", f"-DLP_OPEN_BOARD={opened}",
                 f"-DLP_LAB_BOARD={lab}", "-P", str(script)],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertEqual(result.returncode == 0, success, result.stderr)
            return result.stderr.strip().split("IDENTITY=")[-1]

    def test_channels_do_not_share_update_identity(self):
        board = "waveshare-c5-touch-lcd-169"
        for prefix, kwargs in [("", {"production": board}), ("open:", {"opened": board}),
                               ("lab:", {"opened": board, "lab": board})]:
            value = hashlib.sha256((prefix + board).encode()).hexdigest()[:12]
            self.assertEqual(self.descriptor(board, **kwargs), "0.7.1@" + value)
        self.descriptor(board, lab=board, success=False)
        self.descriptor(board, opened=board, lab=board, production=board, success=False)
        other = "xiao-esp32c5"
        lab = hashlib.sha256(("lab:" + other).encode()).hexdigest()[:12]
        self.assertEqual(self.descriptor(other, opened=other, lab=other), "0.7.1@" + lab)
        self.descriptor(other, opened=other, lab=board, success=False)

    def test_lab_rejects_stale_broadcast_only_capture(self):
        with tempfile.TemporaryDirectory() as work:
            script = Path(work) / "lab-capture.cmake"
            script.write_text(
                'set(LP_LAB_BOARD "waveshare-c5-touch-lcd-169")\n'
                'set(CONFIG_LP_BROADCAST_ONLY ON)\n'
                'include(main/CMakeLists.txt)\n'
            )
            result = subprocess.run(
                ["cmake", "-P", str(script)], cwd=ROOT, capture_output=True, text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Lab GeoNetworking tests require unicast capture", result.stderr)

    def test_hash_matches_each_board(self):
        for profile in (ROOT / "boards").glob("*.defaults"):
            name = profile.stem
            expected = "0.7.1@" + hashlib.sha256(name.encode()).hexdigest()[:12]
            self.assertEqual(self.descriptor(name), expected)
            self.assertEqual(self.descriptor(name, production=name), expected)
        self.assertEqual(self.descriptor(), "0.7.1")

    def test_rejects_mismatched_unknown_and_duplicate_board(self):
        self.descriptor("unknown", success=False)
        self.descriptor("xiao-esp32c5", production="waveshare-c5-touch-lcd-169", success=False)
        self.descriptor("xiao-esp32c5", "waveshare-c5-touch-lcd-169", success=False)
