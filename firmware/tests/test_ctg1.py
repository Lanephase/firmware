"""The shared host framing against the fixed CTG1 vectors and the receive trace."""
import csv
import io
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

with patch.object(sys, "path", [str(Path(__file__).resolve().parents[1] / "scripts"), *sys.path]):
    import ctg1
    import receive_trace

VECTORS = Path(__file__).resolve().parents[2] / "protocol" / "ctg1" / "vectors.hex"


class Framing(unittest.TestCase):
    def test_vectors_round_trip_in_type_order(self):
        records = [bytes.fromhex(line) for line in VECTORS.read_text().split()]
        codes = sorted(ctg1.TYPES.values())[:len(records)]
        for record, code in zip(records, codes, strict=True):
            frame = ctg1.open_record(record[:-1])
            self.assertIsNotNone(frame, record.hex())
            self.assertEqual(frame[4:6], bytes([ctg1.VERSION, code]))
            self.assertEqual(ctg1.record(frame), record)

    def test_damaged_records_are_rejected(self):
        record = ctg1.record(ctg1.prefix("discover") + bytes(4))
        self.assertIsNone(ctg1.open_record(record[:-2] + bytes([record[-2] ^ 1])))
        self.assertIsNone(ctg1.open_record(b"\x05\x01"))
        with self.assertRaises(ValueError):
            ctg1.cobs_decode(b"\x00")

    def test_long_runs_without_zero(self):
        data = bytes(range(1, 256)) * 3
        self.assertEqual(ctg1.cobs_decode(ctg1.cobs_encode(data)), data)
        self.assertNotIn(0, ctg1.cobs_encode(data))


class ReceiveTrace(unittest.TestCase):
    def test_capture_is_written_and_others_are_counted(self):
        payload = b"\x88\x00" + bytes(30)
        header = ctg1.prefix("capture") + struct.pack("<HIQHHHbBBx", 0, 7, 99, 5900, len(payload), len(payload), -60, 1, 0)
        self.assertEqual(len(header), ctg1.HEADERS["capture"])
        stream = io.BytesIO(ctg1.record(header + payload) + ctg1.record(ctg1.prefix("discover") + bytes(4)) + b"\x05\x01\x00")
        pcap, table = io.BytesIO(), io.StringIO()
        stats = receive_trace.record(stream, pcap, table)
        self.assertEqual((stats["frames"], stats["other_records"], stats["bad_cobs"]), (1, 1, 1))
        self.assertTrue(pcap.getvalue().endswith(payload))
        rows = list(csv.reader(io.StringIO(table.getvalue())))
        self.assertEqual(rows[1][2:5], ["7", "99", "5900"])


if __name__ == "__main__":
    unittest.main()
