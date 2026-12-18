#!/usr/bin/env python3
"""Stage a signed ESP32-C5 application on a signed open or Secure Boot device over USB."""

import argparse
import struct
import time
import zlib
from pathlib import Path

REQUEST = struct.Struct("<4sBBHIB3xI")
RESULT = struct.Struct("<4sBBHIi")
CRC = struct.Struct("<I")
MAX_APP_SIZE = 0x7E0000  # Global ceiling. The receiver enforces its actual inactive slot.


def read_signed_image(path):
    size = path.stat().st_size
    if not 8192 <= size <= MAX_APP_SIZE or size % 4096:
        raise ValueError("signed application image must fit the largest supported OTA slot")
    data = path.read_bytes()
    if len(data) != size or data[0] != 0xE9 or data[-4096:-4094] != b"\xe7\x02":
        raise ValueError("expected an ESP application with a Secure Boot v2 signature block")
    return data


def encode_record(data):
    data += CRC.pack(zlib.crc32(data))
    output = bytearray(b"\x00")
    index = 0
    code = 1
    for byte in data:
        if byte:
            output.append(byte)
            code += 1
        if not byte or code == 255:
            output[index] = code
            index = len(output)
            output.append(0)
            code = 1
    output[index] = code
    return bytes(output) + b"\x00"


def decode_record(encoded):
    output = bytearray()
    position = 0
    while position < len(encoded):
        code = encoded[position]
        end = position + code
        if code == 0 or end > len(encoded):
            return None
        output.extend(encoded[position + 1:end])
        position = end
        if code != 255 and position < len(encoded):
            output.append(0)
    if len(output) != RESULT.size + CRC.size:
        return None
    if zlib.crc32(output[:-4]) != CRC.unpack_from(output, RESULT.size)[0]:
        return None
    return RESULT.unpack_from(output)


def exchange(port, request_id, operation, value=0, data=b""):
    packet = REQUEST.pack(b"CTG1", 1, 7, REQUEST.size, request_id, operation, value)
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
        if response is None or response[:5] != (b"CTG1", 1, 8, RESULT.size, request_id):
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
