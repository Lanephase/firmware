#!/usr/bin/env python3
"""Stage a signed ESP32-C5 application on a signed open or Secure Boot device over USB."""

import argparse
import struct
import time
from pathlib import Path

import ctg1
from ctg1 import CRC
from ota_image import read_signed_image

REQUEST = struct.Struct("<4sBBHIB3xI")
RESULT = struct.Struct("<4sBBHIi")
assert (REQUEST.size, RESULT.size) == (ctg1.HEADERS["update"], ctg1.HEADERS["updated"])


def encode_record(data):
    return ctg1.record(data)


def decode_record(encoded):
    frame = ctg1.open_record(encoded)
    if frame is None or len(frame) != RESULT.size:
        return None
    return RESULT.unpack_from(frame)


def exchange(port, request_id, operation, value=0, data=b""):
    packet = REQUEST.pack(ctg1.MAGIC, ctg1.VERSION, ctg1.TYPES["update"], REQUEST.size, request_id, operation, value)
    # A leading delimiter discards any partial record left by an interrupted write.
    port.write(b"\x00" + encode_record(packet + data))
    # Other CTG records, including capture and diagnostics, can arrive first.
    deadline = time.monotonic() + 15
    partial = bytearray()
    while time.monotonic() < deadline:
        byte = port.read(1)
        if not byte:
            continue
        if byte != b"\x00":
            if len(partial) <= RESULT.size + CRC.size:
                partial.extend(byte)
            continue
        response = decode_record(partial)
        partial.clear()
        if response is None or response[:5] != (ctg1.MAGIC, ctg1.VERSION, ctg1.TYPES["updated"], RESULT.size, request_id):
            continue
        if response[5] != 0:
            raise OSError(f"Update command {operation} failed with status {response[5]:#x}")
        return
    raise TimeoutError(f"No reply for update command {operation}")


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="receiver USB serial port")
    parser.add_argument("image", type=Path, help="signed application binary (not the merged image)")
    args = parser.parse_args()
    try:
        data = read_signed_image(args.image)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    size = len(data)
    with serial.Serial(args.port, 460800, timeout=0.1, write_timeout=5) as port:
        request_id = time.monotonic_ns() & 0x7FFFFFFF
        exchange(port, request_id, 1, size)
        try:
            for offset in range(0, size, 1024):
                request_id += 1
                exchange(port, request_id, 2, offset, data[offset:offset + 1024])
            exchange(port, request_id + 1, 3)
        except (KeyboardInterrupt, OSError):
            # Leave the current running image selected if staging failed.
            try:
                exchange(port, request_id + 2, 4)
            except OSError:
                pass
            raise
    print("Signed image staged. Restart the receiver to apply it.")


if __name__ == "__main__":
    main()
