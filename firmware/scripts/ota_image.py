"""Shape checks for a signed ESP32-C5 application image. No transport, no CTG1."""

MAX_APP_SIZE = 0x7E0000  # Global ceiling. The receiver enforces its actual inactive slot.


def read_signed_image(path):
    size = path.stat().st_size
    if not 8192 <= size <= MAX_APP_SIZE or size % 4096:
        raise ValueError("signed application image must fit the largest supported OTA slot")
    data = path.read_bytes()
    if len(data) != size or data[0] != 0xE9 or data[-4096:-4094] != b"\xe7\x02":
        raise ValueError("expected an ESP application with a Secure Boot v2 signature block")
    return data
