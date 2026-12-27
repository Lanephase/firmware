#!/usr/bin/env python3
"""Print CTG1 firmware statistics received over USB CDC."""

import argparse
import datetime
import struct
import time

import ctg1
from ctg1 import cobs_decode  # noqa: F401  (kept for importers)


def first_pcap_packet(path: str) -> bytes:
    with open(path, "rb") as capture:
        header = capture.read(24)
        if header[:4] == b"\xd4\xc3\xb2\xa1":
            byte_order = "<"
        elif header[:4] == b"\xa1\xb2\xc3\xd4":
            byte_order = ">"
        else:
            raise ValueError("only classic PCAP input is supported")
        packet_header = capture.read(16)
        if len(packet_header) != 16:
            raise ValueError("PCAP contains no packets")
        captured_len = struct.unpack_from(byte_order + "I", packet_header, 8)[0]
        packet = capture.read(captured_len)
        if len(packet) != captured_len or not packet or len(packet) > 2352:
            raise ValueError("invalid PCAP packet length")
        return packet


def tx_request(request_id: int, packet: bytes, *, compact: bool = False) -> bytes:
    header = ctg1.prefix("submit") + struct.pack("<IHH", request_id, len(packet), 3 if compact else 1)
    # A leading delimiter discards any partial record left by an interrupted write.
    return b"\x00" + ctg1.record(header + packet)


def print_statistics(record: bytes) -> None:
    """Print one statistics frame given as a decoded record (frame and CRC)."""
    if len(record) == ctg1.HEADERS["boot_fault"] + ctg1.CRC.size:
        frame = ctg1.unseal(record)
        if frame and ctg1.is_type(frame, "boot_fault"):
            recovery, step, error, free, largest, minimum, line, count = struct.unpack_from("<8I", frame, 8)
            print(f"boot_fault recovery={recovery} step={step} error=0x{error:08x} "
                  f"free={free} largest={largest} minimum={minimum} line={line} count={count}")
        return
    size = ctg1.HEADERS["statistics"]
    if len(record) != size + ctg1.CRC.size:
        return
    frame = ctg1.unseal(record)
    if frame is None or not ctg1.is_type(frame, "statistics"):
        return

    values = struct.unpack_from("<21I8H2B", frame, 8)
    flags = values[20]
    ble_payload = f"{values[7] / values[8]:.1f}" if values[8] else "-"
    stamp = datetime.datetime.now().astimezone().isoformat(timespec="milliseconds")
    print(
        f"{stamp} uptime={values[0]}ms sample={values[1]}ms "
        f"wifi={values[2]}pps capture={values[3]}pps "
        f"usb={values[4]}pps/{values[6]}Bps "
        f"ble={values[5]}pps/{values[7]}Bps/{values[8]}nps "
        f"ble_avg={ble_payload}B/notify "
        f"usb_q={values[21]}/{values[22]} ble_q={values[23]}/{values[24]} "
        f"rx_no_buffer={values[9]} rx_oversize={values[10]} "
        f"ble_input_drop={values[11]} usb_output_drop={values[12]} "
        f"ble_output_drop={values[13]} usb_partial_drop={values[14]} "
        f"notify_fail={values[15]} "
        f"flags=0x{flags:02x} mtu={values[25]} "
        f"interval={values[26] * 1.25:g}ms latency={values[27]} "
        f"timeout={values[28] * 10}ms phy={values[29]}/{values[30]}",
        flush=True,
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("device", nargs="?", default="/dev/ttyACM0")
    parser.add_argument("--duration", type=float, default=0, help="seconds; 0 runs until interrupted")
    parser.add_argument("--tx-pcap", help="repeatedly transmit the first PCAP packet")
    parser.add_argument("--tx-rate", type=float, default=10, help="transmit requests per second")
    parser.add_argument("--compact", action="store_true", help="request a TX result without a payload echo")
    args = parser.parse_args()

    import serial

    deadline = time.monotonic() + args.duration if args.duration else None
    packet = first_pcap_packet(args.tx_pcap) if args.tx_pcap else None
    tx_interval = 1 / args.tx_rate
    next_tx = time.monotonic()
    request_id = 1
    record = bytearray()
    with serial.Serial(args.device, 115200, timeout=0.25) as port:
        while deadline is None or time.monotonic() < deadline:
            if packet is not None and time.monotonic() >= next_tx:
                port.write(tx_request(request_id, packet, compact=args.compact))
                request_id = (request_id + 1) & 0xFFFFFFFF
                next_tx += tx_interval
            for value in port.read(4096):
                if value != 0:
                    if len(record) < 8192:
                        record.append(value)
                    continue
                if record:
                    try:
                        print_statistics(cobs_decode(record))
                    except ValueError:
                        pass
                    record.clear()


if __name__ == "__main__":
    main()
