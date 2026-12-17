import csv
import io
from pathlib import Path
import struct
import sys
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import cca_probe


def paired():
    return [dict(zip(cca_probe.FIELDS, ["020000000001", 5900, 4000000, seq, 100000,
                0, 1, 200 + ref * 40, 100, "", ref, "fit" if seq < 50 else "check"]))
            for seq in range(100) for ref in [(seq % 5) * 25000]]


class ProbeChecks(unittest.TestCase):
    def test_reference(self):
        profile = cca_probe.fit(paired())
        self.assertIn("LP_CCA_CHANNEL 0", profile)
        self.assertIn("LP_CCA_GAIN (0.025)", profile)
        for key, value in [("device", "020000000002"), ("armed", 1), ("elapsed_us", 95000),
                           ("reference_us", 60000), ("sequence", 0), ("ticks", 1)]:
            with self.subTest(key=key):
                rows = paired()
                rows[75][key] = value
                with self.assertRaises(ValueError):
                    cca_probe.fit(rows)

    def test_usb(self):
        body = struct.pack("<4sBBH6I6sBB", b"CTG1", 1, 65, 40, 3, 100000, 4000000,
                           230, 2700, 0xffffffff, bytes.fromhex("020000000001"), 4, 2)
        raw = body + struct.pack("<I", zlib.crc32(body))
        wire = b"".join(bytes([len(part)+1]) + part for part in raw.split(b"\0")) + b"\0"
        output = io.StringIO()
        cca_probe.capture(io.BytesIO(b"x"*5000 + b"\0" + wire + wire[:-2] + b"Y\0"), output)
        rows = list(csv.DictReader(io.StringIO(output.getvalue())))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["raw1"], "2700")
        self.assertEqual(rows[0]["mhz"], "5900")
        self.assertEqual(rows[0]["admitted_us"], "")
