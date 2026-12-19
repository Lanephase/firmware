#!/usr/bin/env python3
"""Stage a signed ESP32-C5 application over an enrolled BLE connection."""

import argparse
import asyncio
import secrets
from pathlib import Path

import ctg1
from ota_image import read_signed_image
from update_usb import CRC, REQUEST, RESULT, decode_record, encode_record

SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
WRITE = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
NOTIFY = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"


class Responses:
    """Reassemble fragmented control replies and ignore concurrent capture traffic."""

    def __init__(self):
        self.pending = bytearray()
        self.discarding = False
        self.request_id = None
        self.result = None

    def receive(self, _, fragment):
        for byte in fragment:
            if byte == 0:
                if not self.discarding and self.result is not None and not self.result.done():
                    response = decode_record(self.pending)
                    if response is not None and response[:5] == (
                        ctg1.MAGIC, ctg1.VERSION, ctg1.TYPES["updated"], RESULT.size, self.request_id
                    ):
                        self.result.set_result(response[5])
                self.discarding = False
                self.pending.clear()
            elif len(self.pending) < RESULT.size + CRC.size + 1 and not self.discarding:
                self.pending.append(byte)
            else:
                self.discarding = True


async def update(client, data):
    responses = Responses()
    await client.start_notify(NOTIFY, responses.receive)
    request_id = secrets.randbits(24)

    async def exchange(operation, value=0, payload=b""):
        nonlocal request_id
        request_id += 1
        responses.request_id = request_id
        responses.result = asyncio.get_running_loop().create_future()
        frame = encode_record(REQUEST.pack(ctg1.MAGIC, ctg1.VERSION, ctg1.TYPES["update"], REQUEST.size,
                                          request_id, operation, value) + payload)
        # A leading delimiter lets ABORT recover after an interrupted record.
        if operation == 4:
            frame = b"\x00" + frame
        # The negotiated MTU may grow after the first write. Both Bleak and
        # the receiver cap an acknowledged attribute write at 512 bytes.
        write_size = min(512, max(20, client.mtu_size - 3))
        async with asyncio.timeout(20):
            for offset in range(0, len(frame), write_size):
                await client.write_gatt_char(WRITE, frame[offset:offset + write_size], response=True)
            status = await responses.result
        if status:
            raise OSError(f"Update command {operation} failed with status {status:#x}")

    await exchange(1, len(data))
    try:
        for offset in range(0, len(data), 1024):
            await exchange(2, offset, data[offset:offset + 1024])
        await exchange(3)
    except (Exception, asyncio.CancelledError):
        # A lost connection aborts on the device. When still connected, release
        # the slot immediately rather than waiting for the inactivity timeout.
        if client.is_connected:
            try:
                async with asyncio.timeout(2):
                    await exchange(4)
            except Exception:
                pass
        raise


async def run(device, image):
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError

    try:
        receiver = await BleakScanner.find_device_by_address(device, service_uuids=[SERVICE])
        if receiver is None:
            raise OSError("Receiver not found. Use its address or the UUID the host assigned.")
        async with BleakClient(receiver, services=[SERVICE]) as client:
            await update(client, image)
    except BleakError as error:
        raise OSError(f"Bluetooth update failed: {error}") from error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device", help="enrolled receiver BLE address or host-assigned Bluetooth UUID")
    parser.add_argument("image", type=Path, help="Secure Boot v2 signed ESP application")
    args = parser.parse_args()
    try:
        asyncio.run(run(args.device, read_signed_image(args.image)))
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print("Signed image staged. Restart the receiver to apply it.")


if __name__ == "__main__":
    main()
