"""Read-only CTG1 USB capture. Never sends a receiver command."""
import argparse
from collections import Counter
import csv
from pathlib import Path
import struct
import sys
import time

import ctg1


def record(source, pcap, metadata, seconds=0):
    pcap.write(struct.pack("<IHHIIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 105))
    table = csv.writer(metadata)
    table.writerow(["frame", "host_us", "sequence", "device_us", "MHz", "rssi_dBm", "type", "state"])
    stats = Counter()
    last = None
    buf = bytearray()
    start = time.monotonic()
    try:
        while not seconds or time.monotonic() - start < seconds:
            data = source.read(4096)
            if not data:
                if not hasattr(source, "in_waiting"):
                    break
                continue
            buf.extend(data)
            while 0 in buf:
                end = buf.index(0)
                encoded = bytes(buf[:end])
                del buf[:end+1]
                if not encoded:
                    continue
                try:
                    data = ctg1.cobs_decode(encoded)
                except ValueError:
                    stats["bad_cobs"] += 1
                    continue
                if not ctg1.is_type(data, "capture"):
                    stats["other_records"] += 1
                    continue
                frame = ctg1.unseal(data)
                if frame is None or len(frame) < ctg1.HEADERS["capture"]:
                    stats["bad_crc"] += 1
                    continue
                seq, device, freq, original, size, rssi, kind, state = struct.unpack_from(
                    "<IQHHHbBB", frame, 10)
                if size != len(frame) - ctg1.HEADERS["capture"] or not 0 < size <= original:
                    stats["invalid_length"] += 1
                    continue
                if last is not None and seq != (last + 1) % (1 << 32):
                    stats["sequence_discontinuities"] += 1
                last = seq
                now = time.time_ns() // 1000
                pcap.write(struct.pack("<IIII", *divmod(now, 1000000), size, original))
                pcap.write(frame[ctg1.HEADERS["capture"]:])
                stats["frames"] += 1
                table.writerow([stats["frames"], now, seq, device, freq, rssi, kind, state])
            if len(buf) > 8192:
                stats["oversize"] += 1
                buf.clear()
    except KeyboardInterrupt:
        pass
    if buf:
        stats["partial_tail"] += 1
    return stats


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("receiver")
    parser.add_argument("directory", type=Path)
    parser.add_argument("--seconds", type=int, default=0)
    args = parser.parse_args()
    if args.seconds < 0:
        parser.error("duration must be nonnegative")
    import serial
    with serial.Serial(args.receiver, 115200, timeout=.1, exclusive=True) as source:
        args.directory.mkdir(parents=True, exist_ok=False)
        with (args.directory / "rx.pcap").open("xb") as pcap, \
                (args.directory / "rx.csv").open("x", newline="") as metadata:
            totals = record(source, pcap, metadata, args.seconds)
    print(dict(totals))
    if not totals["frames"]:
        sys.exit("No valid receiver captures")
