"""Exercise the actual A/B update state machine with fake ESP-IDF and BLE boundaries."""

import asyncio
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

C_SOURCES = Path(__file__).resolve().parent / "c"

ROOT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
    from update_ble import Responses
    from update_usb import RESULT, encode_record

HEADER = (C_SOURCES / "update_fakes.h").read_text()
RUNNER = (C_SOURCES / "update.c").read_text()


class UpdateStateMachine(unittest.TestCase):
    def test_signed_board_bound_update_and_session_isolation(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "esp_ota_ops.h").write_text(HEADER)
            (directory / "esp_secure_boot.h").write_text(
                "#include <stdbool.h>\nbool esp_secure_boot_enabled(void);\n"
            )
            (directory / "esp_timer.h").write_text(
                "#include <stdint.h>\nint64_t esp_timer_get_time(void);\n"
            )
            (directory / "esp_err.h").write_text("typedef int esp_err_t;\n")
            runner = directory / "runner.c"
            runner.write_text(RUNNER)
            check = directory / "check"
            for secure, software in ((0, 0), (1, 0), (0, 1)):
                subprocess.run(
                    ["cc", "-Wall", "-Wextra", "-Werror", "-I", str(directory),
                     f"-DCONFIG_SECURE_BOOT={secure}",
                     f"-DCONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT={software}",
                     f"-DCONFIG_SECURE_SIGNED_APPS_RSA_SCHEME={software}", str(ROOT / "main/update.c"),
                     str(runner), "-o", str(check)],
                    check=True,
                )
                subprocess.run([str(check)], check=True)


class BluetoothUpdateReply(unittest.IsolatedAsyncioTestCase):
    async def test_fragmented_reply_is_selected_among_other_records(self):
        responses = Responses()
        responses.request_id = 42
        responses.result = asyncio.get_running_loop().create_future()

        def result(request_id, status):
            return encode_record(RESULT.pack(b"CTG1", 1, 8, RESULT.size, request_id, status))

        capture = encode_record(bytes(range(120)))
        responses.receive(None, capture[:40])
        responses.receive(None, capture[40:] + result(41, 0))
        self.assertFalse(responses.result.done())

        expected = result(42, 0x1503)
        responses.receive(None, expected[:4])
        self.assertFalse(responses.result.done())
        responses.receive(None, expected[4:])
        self.assertEqual(responses.result.result(), 0x1503)


class BluetoothWriteTests(unittest.IsolatedAsyncioTestCase):
    async def test_mtu_changes_and_mid_record_failure(self):
        with patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
            from update_ble import update
            from monitor_stats import cobs_decode

        class Client:
            is_connected = True
            mtu_size = 23

            def __init__(self, fail):
                self.fail = fail
                self.writes = []
                self.ops = []
                self.record = bytearray()

            async def start_notify(self, _, receive):
                self.receive = receive

            async def write_gatt_char(self, _, data, *, response):
                assert response
                self.writes.append(len(data))
                if self.fail and len(self.writes) == 4:
                    raise RuntimeError("interrupted write")
                if data.startswith(b"\x00"):
                    self.record.clear()
                    data = data[1:]
                self.record.extend(data)
                if self.record[-1] != 0:
                    return
                raw = cobs_decode(self.record[:-1])
                self.record.clear()
                self.ops.append(raw[12])
                self.mtu_size = 517
                request_id = int.from_bytes(raw[8:12], "little")
                self.receive(None, encode_record(RESULT.pack(b"CTG1", 1, 8, RESULT.size, request_id, 0)))

        client = Client(False)
        await update(client, bytes(1025))
        self.assertEqual(client.ops, [1, 2, 2, 3])
        self.assertEqual(client.writes[:5], [20, 6, 512, 512, 26])
        client = Client(True)
        with self.assertRaisesRegex(RuntimeError, "interrupted"):
            await update(client, bytes(1025))
        self.assertEqual(client.ops, [1, 4])
