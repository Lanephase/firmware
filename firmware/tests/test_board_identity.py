"""Cross-check CMake's CTG1 descriptor against the Swift receiver convention."""

import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BoardIdentity(unittest.TestCase):
    def descriptor(self, *boards, production="", success=True):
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
                 f"-DCITS_PRODUCTION_BOARD={production}", "-P", str(script)],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertEqual(result.returncode == 0, success, result.stderr)
            return result.stderr.strip().split("IDENTITY=")[-1]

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
