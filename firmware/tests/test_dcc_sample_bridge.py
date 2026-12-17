import struct
import sys
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import dcc_sample_bridge


def decode_record(encoded):
    decoded = bytearray()
    position = 0
    while position < len(encoded) - 1:
        code = encoded[position]
        end = position + code
        if code == 0 or end > len(encoded) - 1:
            raise ValueError("bad COBS")
        decoded.extend(encoded[position + 1:end])
        position = end
        if code != 0xFF and position < len(encoded) - 1:
            decoded.append(0)
    return bytes(decoded)


class DccSampleBridge(unittest.TestCase):
    def test_sample_record_has_type_sequence_busy_time_crc_and_delimiter(self):
        encoded = dcc_sample_bridge.encode_sample(0x10203040, 62_500)
        self.assertEqual(encoded[-1], 0)
        decoded = decode_record(encoded)
        self.assertEqual(len(decoded), 20)
        self.assertEqual(
            struct.unpack_from("<4sBBHII", decoded),
            (b"CTG1", 1, 0x40, 16, 0x10203040, 62_500),
        )
        self.assertEqual(zlib.crc32(decoded[:-4]), struct.unpack_from("<I", decoded, 16)[0])

    def test_stdin_values_are_only_bounded_measured_microseconds(self):
        self.assertEqual(dcc_sample_bridge.parse_busy_time("62500\n"), 62_500)
        self.assertEqual(dcc_sample_bridge.parse_busy_time("# instrument header\n"), None)
        for line in ("", "100001", "-1", "12, 34", "busy"):
            if not line:
                continue
            with self.subTest(line=line), self.assertRaises(ValueError):
                dcc_sample_bridge.parse_busy_time(line)


if __name__ == "__main__":
    unittest.main()
