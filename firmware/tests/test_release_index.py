import hashlib
import json
from pathlib import Path
import subprocess
import struct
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
        self.assertFalse(narrow["releaseEnabled"])
        self.assertEqual(narrow["flashMiB"], 4)
        self.assertEqual(len({b["png"] for b in boards}), len(boards))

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

    def test_offline_roundtrip_and_tamper(self):
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            out = d / "package"
            private, public = d / "test.pem", d / "test.pub"
            subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", private], check=True)
            subprocess.run(["openssl", "pkey", "-in", private, "-pubout", "-out", public], check=True)
            data = bytearray(0x20100)
            layout = [(1, 1, 0xf000, 0x1000), (1, 0, 0x10000, 8192),
                      (0, 16, 0x20000, 0x3e0000), (0, 17, 0x400000, 0x3e0000),
                      (1, 2, 0x7e0000, 0x20000)]
            for i, row in enumerate(layout):
                struct.pack_into("<HBBII", data, 0x8000 + i*32, 0x50aa, *row)
            data[0x80a0:0x80a2] = b"\xeb\xeb"
            data[0x2000] = 233
            data[0x200c] = 23
            data[0x20000] = 233
            data[0x2000c] = 23
            data[0x20030:0x20035] = b"1.0.0"
            board = release.catalog()[0]["id"]
            data[0x20035:0x20042] = b"@" + hashlib.sha256(board.encode()).hexdigest()[:12].encode()
            segments = [dict(offset=o, size=8192 if o == 65536 else 256) for o in release.LIMITS]
            image = dict(board=board, file="receiver.bin", segments=segments, chip="esp32c5",
                         sha256=hashlib.sha256(data).hexdigest(), size=len(data))
            (d / "receiver.bin").write_bytes(data)
            (d / "firmware-manifest.json").write_text(json.dumps(
                dict(schema=1, version="1.0.0", images=[image])))
            subprocess.run([sys.executable, ROOT / "scripts/release_index.py", "package",
                            "--source", d, "--out", out, "--private", private,
                            "--public", public, "--board", board], check=True)
            with self.assertRaises(ValueError):
                release.verify(out, public, "v2.0.0")
            (out / "receiver.bin").write_bytes(data[:-1])
            with self.assertRaises(ValueError):
                release.verify(out, public, "v1.0.0")
            (out / release.INDEX).write_text("{}")
            with self.assertRaises(subprocess.CalledProcessError):
                release.verify(out, public, "v1.0.0")
