"""Keep a maximum-size USB request inside the IDF receive ring buffer."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
PLATFORM = (ROOT / "main/platform.h").read_text() + (ROOT / "main/usb_link.c").read_text()
USB_PACKET = 64  # USB Serial/JTAG full-speed bulk packet, read by the ISR at once.


def macro(name, packet_bytes):
    """Evaluate one of the integer size macros from platform.h or usb_link.c."""
    match = re.search(rf"^#define {name} (.+)$", PLATFORM, re.M)
    if not match:
        raise AssertionError(f"{name} is not defined")
    expression = match.group(1)
    expression = re.sub(r"/\*.*?\*/", "", expression)
    expression = expression.replace("CONFIG_LP_MAX_PACKET_BYTES", str(packet_bytes))
    for other in ("LP_DECODED_MAX", "LP_ENCODED_MAX"):
        if other in expression and other != name:
            expression = expression.replace(other, str(macro(other, packet_bytes)))
    return eval(expression.replace("/", "//"), {"__builtins__": {}})


def cobs_size(decoded):
    """Worst-case encoded record with leading and trailing delimiter."""
    return decoded + decoded // 254 + 1 + 2


class UsbInputTest(unittest.TestCase):
    def test_driver_uses_sized_ring_buffer(self):
        self.assertIn(".rx_buffer_size = USB_RX_BUFFER", PLATFORM)
        self.assertNotIn(".rx_buffer_size = 1024", PLATFORM)

    def test_maximum_submission_fits_with_a_following_packet(self):
        for packet in (2352, 4096):
            with self.subTest(packet=packet):
                request = cobs_size(16 + packet + 4)
                buffer = macro("USB_RX_BUFFER", packet)
                # The ISR drops a whole USB packet when it does not fit, so one
                # complete request plus the next packet must fit at once.
                self.assertGreaterEqual(buffer, request + USB_PACKET)
                self.assertGreaterEqual(buffer, 2 * macro("LP_ENCODED_MAX", packet))


if __name__ == "__main__":
    unittest.main()
