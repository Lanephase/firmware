import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
    import release_index as release


class ReleaseIndex(unittest.TestCase):
    def test_artwork_is_unique_and_embedded(self):
        boards = release.catalog()
        self.assertEqual({b["id"] for b in boards}, {f.stem for f in (ROOT / "boards").glob("*.defaults")})
        narrow = next(b for b in boards if b["id"] == "waveshare-c5-lcd-147")
        self.assertEqual(narrow["display"], {"width": 172, "height": 320, "touch": False, "inches": 1.47})
        self.assertTrue(narrow["releaseEnabled"])
        self.assertEqual(narrow["flashMiB"], 4)
        self.assertEqual(len({b["png"] for b in boards}), len(boards))

    def test_boards_without_psram_save_internal_heap(self):
        boards = {b["id"]: b for b in release.catalog()}
        for name in ("waveshare-c5-lcd-147", "waveshare-c5-mini-kit"):
            self.assertEqual(boards[name]["flashMiB"], 4)
            defaults = (ROOT / "boards" / (name + ".defaults")).read_text()
            self.assertIn("CONFIG_LP_BLE_OUTPUT_SLOTS=6\n", defaults)
            for option in ("IRAM_OPT", "EXTRA_IRAM_OPT", "RX_IRAM_OPT"):
                self.assertIn(f"# CONFIG_ESP_WIFI_{option} is not set\n", defaults)
        self.assertFalse(boards["waveshare-c5-mini-kit"]["releaseEnabled"])

    def test_open_identity_and_single_signature(self):
        board = release.catalog()[0]["id"]
        data = bytearray(8192)
        data[0], data[12] = 233, 23
        data[48:66] = b"1.0.0@" + hashlib.sha256(("open:" + board).encode()).hexdigest()[:12].encode()
        data[4096:4098] = bytes([231, 2])
        data[4096+1216:] = b"\xff" * (4096-1216)
        def check(mode):
            release.validate(dict(board=board, chip="esp32c5", mode=mode, size=len(data),
                                  sha256=hashlib.sha256(data).hexdigest()), data, "1.0.0")
        check("open-ota")
        with self.assertRaisesRegex(ValueError, "version or board"):
            check("ota")
        data[4096+1216] = 231
        with self.assertRaisesRegex(ValueError, "block zero"):
            check("open-ota")

    def test_verify_accepts_only_lpfw_indexes(self):
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            private, public = d / "test.pem", d / "test.pub"
            subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", private], check=True)
            subprocess.run(["openssl", "pkey", "-in", private, "-pubout", "-out", public], check=True)
            (d / release.INDEX).write_text(json.dumps(dict(schema=2, tag="v1.0.0", boards=[], images=[])))
            subprocess.run(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", private,
                            "-in", d / release.INDEX, "-out", d / release.SIG], check=True)
            with self.assertRaisesRegex(ValueError, "schema 3"):
                release.verify(d, public, "v1.0.0")
            (d / release.INDEX).write_text("{}")
            with self.assertRaises(subprocess.CalledProcessError):
                release.verify(d, public, "v1.0.0")
