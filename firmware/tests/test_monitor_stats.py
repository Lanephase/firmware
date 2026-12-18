import contextlib
import io
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch
import zlib

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1] / "scripts"), *sys.path]):
    from monitor_stats import cobs_decode, print_statistics, tx_request


class Monitor(unittest.TestCase):
    def test_tx_flags_and_crc(self):
        for compact, flags in [(False, 1), (True, 3)]:
            record = tx_request(7, b"abc", compact=compact)
            self.assertEqual((record[0], record[-1]), (0, 0))
            raw = cobs_decode(record[1:-1])
            self.assertEqual(struct.unpack_from("<IHH", raw, 8), (7, 3, flags))
            self.assertEqual(zlib.crc32(raw[:-4]), int.from_bytes(raw[-4:], "little"))

    def test_counter_offsets_and_crc(self):
        raw = struct.pack("<4sBBH21I8H2B2x", b"CTG1", 1, 6, 112, *range(31))
        frame = raw + struct.pack("<I", zlib.crc32(raw))
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            print_statistics(frame)
            print_statistics(frame[:-1] + bytes([frame[-1] ^ 1]))
        self.assertEqual(len(output.getvalue().splitlines()), 1)
        for value in ["usb_q=21/22", "ble_q=23/24", "ble_input_drop=11", "notify_fail=15"]:
            self.assertIn(value, output.getvalue())
