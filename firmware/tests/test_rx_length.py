"""Deliver exactly the received MPDU from the promiscuous callback."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "main/platform.c").read_text()


class RxLengthTest(unittest.TestCase):
    def setUp(self):
        start = SOURCE.index("static void sniffer(")
        self.body = SOURCE[start:SOURCE.index("lp_rs_capture(", start)]

    def test_c5_trailer_and_minimum(self):
        values = dict(re.findall(r"#define LP_RX_(MIN_MPDU|C5_TRAILER) (\d+)", SOURCE))
        self.assertEqual(values, {"MIN_MPDU": "24", "C5_TRAILER": "8"})

    def test_c5_trims_the_trailer_before_subtracting(self):
        c5 = self.body[self.body.index("#if CONFIG_IDF_TARGET_ESP32C5"):self.body.index("#elif")]
        guard = c5.index("dump_len < LP_RX_MIN_MPDU + LP_RX_C5_TRAILER) return;")
        self.assertLess(guard, c5.index("dump_len - LP_RX_C5_TRAILER"))

    def test_other_targets_keep_their_length(self):
        rest = self.body[self.body.index("#elif CONFIG_SOC_WIFI_HE_SUPPORT"):]
        self.assertIn("size_t len = packet->rx_ctrl.dump_len;", rest)
        self.assertIn("size_t len = packet->rx_ctrl.sig_len - 4;", rest)


if __name__ == "__main__":
    unittest.main()
