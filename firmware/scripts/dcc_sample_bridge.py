#!/usr/bin/env python3
"""Forward real 100 ms busy-time samples from stdin to a Lab receiver over USB."""

import argparse
import struct
import sys
import time
import zlib

HEADER = struct.Struct("<4sBBHII")
CRC = struct.Struct("<I")
TYPE_CBR_SAMPLE = 0x40
SAMPLE_WINDOW_US = 100_000


def cobs_record(decoded):
    output = bytearray(1)
    code_index = 0
    code = 1
    for byte in decoded:
        if byte == 0:
            output[code_index] = code
            code_index = len(output)
            output.append(0)
            code = 1
        else:
            output.append(byte)
            code += 1
            if code == 0xFF:
                output[code_index] = code
                code_index = len(output)
                output.append(0)
                code = 1
    output[code_index] = code
    output.append(0)
    return bytes(output)


def encode_sample(sequence, busy_us):
    if not 0 <= busy_us <= SAMPLE_WINDOW_US:
        raise ValueError("busy time must be between 0 and 100000 microseconds")
    header = HEADER.pack(b"CTG1", 1, TYPE_CBR_SAMPLE, HEADER.size, sequence, busy_us)
    decoded = header + CRC.pack(zlib.crc32(header))
    return cobs_record(decoded)


def parse_busy_time(line):
    value = line.strip()
    if not value or value.startswith("#"):
        return None
    fields = value.replace(",", " ").split()
    if len(fields) != 1:
        raise ValueError("expected one busy-time value in microseconds per line")
    try:
        busy_us = int(fields[0], 0)
    except ValueError as error:
        raise ValueError("busy-time value must be an integer in microseconds") from error
    if not 0 <= busy_us <= SAMPLE_WINDOW_US:
        raise ValueError("busy-time value must be between 0 and 100000 microseconds")
    return busy_us


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="USB Serial/JTAG device, for example /dev/cu.usbmodem1101")
    parser.add_argument("--baud", type=int, default=115200, help="serial port setting, default 115200")
    args = parser.parse_args()

    sequence = (time.monotonic_ns() // 100_000_000) & 0xFFFFFFFF
    with serial.Serial(args.port, args.baud, timeout=0.1, write_timeout=1) as port:
        for line_number, line in enumerate(sys.stdin, 1):
            try:
                busy_us = parse_busy_time(line)
                if busy_us is None:
                    continue
                # A leading delimiter discards any partial record left on the receiver.
                frame = b"\x00" + encode_sample(sequence, busy_us)
                written = port.write(frame)
                if written != len(frame):
                    raise OSError("USB serial write was incomplete")
                port.flush()
                sequence = (sequence + 1) & 0xFFFFFFFF
            except (OSError, ValueError) as error:
                print(f"line {line_number}: {error}", file=sys.stderr)


if __name__ == "__main__":
    main()
