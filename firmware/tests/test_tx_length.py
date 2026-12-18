"""Keep raw 802.11 submissions inside the length the Wi-Fi driver accepts."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "main/tx_custom.h").read_text()
SOURCE = (ROOT / "main/tx_custom.c").read_text()


class TxLengthTest(unittest.TestCase):
    def test_driver_limits_match_esp_wifi_80211_tx(self):
        limits = dict(re.findall(r"#define LP_WIFI_TX_(MIN|MAX)_BYTES (\d+)", HEADER))
        self.assertEqual(limits, {"MIN": "24", "MAX": "1500"})

    def test_lengths_are_checked_before_the_driver_lock(self):
        body = SOURCE[SOURCE.index("esp_err_t lp_wifi_80211_tx("):]
        check = body.index("len > LP_WIFI_TX_MAX_BYTES")
        self.assertLess(body.index("len < LP_WIFI_TX_MIN_BYTES"), body.index("return ESP_ERR_INVALID_ARG"))
        self.assertLess(check, body.index("return ESP_ERR_INVALID_ARG"))
        self.assertLess(check, body.index("_mutex_lock"))
        self.assertLess(check, body.index("submit_to_driver"))


if __name__ == "__main__":
    unittest.main()
