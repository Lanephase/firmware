#!/usr/bin/env python3
"""Forward real 100 ms busy-time samples from stdin to a Lab receiver over USB."""

import argparse
import struct
import sys
import time

import ctg1

SAMPLE = struct.Struct("<II")
SAMPLE_WINDOW_US = ctg1.SCHEMA["dcc"]["windowUs"]
assert ctg1.PREFIX.size + SAMPLE.size == ctg1.HEADERS["dcc_sample"]


def encode_sample(sequence, busy_us):
    if not 0 <= busy_us <= SAMPLE_WINDOW_US:
        raise ValueError("busy time must be between 0 and 100000 microseconds")
    return ctg1.record(ctg1.prefix("dcc_sample") + SAMPLE.pack(sequence, busy_us))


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
