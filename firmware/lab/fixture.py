"""Watch a real Lanephase USB receiver. Only signed fixture snapshots count."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys
import time
import zlib

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
from cryptography.exceptions import InvalidSignature
import serial

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from monitor_stats import cobs_decode

SNAP = bytes.fromhex("aaaa0300000088b5")


class Fixture:
    def __init__(self, path):
        catalog = (path / "catalog.json").read_bytes()
        self.digest = hashlib.sha256(catalog).digest()
        self.catalog = json.loads(catalog)
        self.key = Ed25519PublicKey.from_public_bytes((path / "lab.pub").read_bytes())

    def verify(self, record):
        if len(record) != 512 or record[:40] != b"LP-TEST1" + self.digest:
            raise ValueError("unexpected lab dataset")
        self.key.verify(record[448:], record[:448])
        tick, count = struct.unpack_from(">HB", record, 40)
        if tick >= 900 or not 1 <= count <= 31 or any(record[43 + 13 * count:448]):
            raise ValueError("invalid snapshot")
        stations = {}
        for i in range(count):
            index, report, left, duration, speed, lat, lon = struct.unpack_from(
                ">BBBBBii", record, 43 + 13 * i)
            item = self.catalog["stations"][index]
            if item["id"] in stations or left > duration:
                raise ValueError("invalid station")
            stations[item["id"]] = dict(report=self.catalog["reports"][report],
                                        remaining=left, duration=duration,
                                        speed=None if speed == 255 else speed,
                                        lat=lat / 1e7, lon=lon / 1e7)
        return tick, stations

    def capture(self, frame):
        if frame[:8] != b"CTG1\x01\x01\x20\x00" or frame[56:64] != SNAP:
            return None
        if len(frame) not in (580, 584) or frame[30] or frame[32] != 8:
            raise ValueError("invalid capture")
        frequency, original, captured, rssi = struct.unpack_from("<HHHb", frame, 22)
        if original != captured or captured != len(frame) - 36 or frequency != 5900:
            raise ValueError("invalid metadata")
        if zlib.crc32(frame[:-4]) != int.from_bytes(frame[-4:], "little"):
            raise ValueError("capture CRC")
        tick, stations = self.verify(frame[64:576])
        return tick, stations, rssi


def run(fixture, tx, rx, verbose):
    tx.reset_input_buffer()
    tx.write(b"STOP\n")
    deadline = time.monotonic() + 3
    while tx.readline().strip() != b"LAB STOP":
        if time.monotonic() > deadline:
            raise RuntimeError("no lab simulator acknowledgement")
    rx.reset_input_buffer()
    start = time.monotonic()
    last = start
    active = False
    expected = 0
    pending = bytearray()
    while True:
        pending.extend(rx.read(4096))
        now = time.monotonic()
        if now - last > 5:
            raise RuntimeError("no receiver heartbeat or signed snapshot within five seconds")
        while 0 in pending:
            end = pending.index(0)
            try:
                frame = cobs_decode(bytes(pending[:end]))
            except ValueError:
                continue
            finally:
                del pending[:end + 1]
            if not active:
                if (len(frame) == 116 and frame[:8] == b"CTG1\x01\x06p\0"
                        and zlib.crc32(frame[:-4]) == int.from_bytes(frame[-4:], "little")):
                    tx.write(b"START SHIELDED LAB\n")
                    active = True
                    last = now
                    keep = now + 0.5
                continue
            result = fixture.capture(frame)
            if result is None:
                continue
            tick, stations, rssi = result
            if tick != expected:
                print(f"DISCONTINUITY expected={expected} got={tick}", file=sys.stderr)
            expected = (tick + 1) % 900
            last = now
            print(f"LAB {tick:03}/899 {rssi} dBm {len(stations)} stations",
                  json.dumps(stations) if verbose else "", flush=True)
        if len(pending) > 8192:
            pending.clear()
        if active and now >= keep:
            tx.write(b"KEEP\n")
            keep = now + 0.5
        if tx.in_waiting:
            status = tx.readline().strip()
            if status in (b"LAB ERROR", b"LAB BAD DATA"):
                raise RuntimeError(status)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dataset", type=Path)
    parser.add_argument("--receiver", required=True)
    parser.add_argument("--simulator", required=True)
    parser.add_argument("--shielded-lab", action="store_true", required=True)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    fixture = Fixture(args.dataset)
    data = (args.dataset / "hannover.bin").read_bytes()
    if len(data) != 900 * 512 or any(
        fixture.verify(data[i * 512:(i + 1) * 512])[0] != i for i in range(900)
    ):
        sys.exit("Invalid lab timeline")
    if Path(args.receiver).samefile(args.simulator):
        parser.error("two different devices required")
    with serial.Serial(args.receiver, 115200, timeout=.1, exclusive=True) as rx, \
            serial.Serial(args.simulator, 115200, timeout=.1, write_timeout=.2, exclusive=True) as tx:
        try:
            run(fixture, tx, rx, args.verbose)
        except KeyboardInterrupt:
            pass
        except InvalidSignature:
            sys.exit("Invalid lab signature")
        finally:
            tx.write(b"STOP\n")
            tx.flush()
