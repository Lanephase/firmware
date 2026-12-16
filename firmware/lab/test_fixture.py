import struct
import sys
import zlib
from pathlib import Path
from unittest.mock import patch

from fixture import Fixture, InvalidSignature, SNAP, run
from monitor_stats import cobs_encode


def capture(record):
    frame = bytearray(576)
    frame[:8] = b"CTG1\x01\x01\x20\x00"
    struct.pack_into("<HHHb", frame, 22, 5900, 544, 544, -62)
    frame[32] = 8
    frame[56:64] = SNAP
    frame[64:] = record
    return frame + struct.pack("<I", zlib.crc32(frame))


def reject(f, error):
    try:
        f()
    except error:
        return
    raise AssertionError("invalid input accepted")


if __name__ == "__main__":
    path = Path(sys.argv[1])
    fixture = Fixture(path)
    stream = (path / "hannover.bin").read_bytes()
    assert len(stream) == 900 * 512
    counts, phases, positions = set(), set(), set()
    for i in range(901):
        start = i % 900 * 512
        frame = bytes(capture(stream[start:start + 512]))
        tick, stations, rssi = fixture.capture(frame)
        assert tick == i % 900 and rssi == -62
        counts.add(len(stations))
        phases.add(stations["oper"]["report"])
        positions.update((s["lat"], s["lon"]) for s in stations.values() if s["speed"] is not None)
    assert len(counts) >= 2 and len(positions) > 500 and len(phases) == 4
    reject(lambda: fixture.capture(frame[:-1]), ValueError)
    reject(lambda: fixture.capture(frame[:-1] + bytes([frame[-1] ^ 1])), ValueError)
    reject(lambda: fixture.verify(bytes(512)), ValueError)
    for offset in (41, 98, 511):
        bad = bytearray(stream[:512])
        bad[offset] ^= 1
        reject(lambda: fixture.capture(bytes(capture(bad))), InvalidSignature)
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
    with patch.object(fixture, "key", Ed25519PrivateKey.generate().public_key()):
        reject(lambda: fixture.capture(frame), InvalidSignature)


    class Port:
        in_waiting = 0

        def __init__(self):
            self.commands = []
            stats = b"CTG1\x01\x06p\0" + bytes(104)
            self.data = [stats + struct.pack("<I", zlib.crc32(stats)), frame]

        def read(self, n):
            return cobs_encode(self.data.pop(0)) + b"\0" if self.data else b""

        def readline(self):
            return b"LAB STOP\n"

        def write(self, data):
            self.commands.append(data)

        def reset_input_buffer(self):
            pass


    tx = Port()
    with patch("fixture.time.monotonic", side_effect=[0, 0, 1, 2, 8]):
        reject(lambda: run(fixture, tx, Port(), False), RuntimeError)
    assert tx.commands == [b"STOP\n", b"START SHIELDED LAB\n", b"KEEP\n"]
    print("Verified 900 ticks, wrap, events, phases, motion, CRC, signatures and timeout.")
