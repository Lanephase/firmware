"""Exercise the actual A/B update state machine with fake ESP-IDF and BLE boundaries."""

import asyncio
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
    from update_ble import Responses
    from update_usb import RESULT, encode_record

HEADER = """
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
typedef int esp_ota_handle_t;
typedef struct { uint32_t size; } esp_partition_t;
typedef struct {
    char project_name[32];
    char version[32];
    uint32_t secure_version;
} esp_app_desc_t;
enum { ESP_OK, ESP_ERR_NOT_SUPPORTED, ESP_ERR_INVALID_STATE,
       ESP_ERR_INVALID_SIZE, ESP_ERR_OTA_VALIDATE_FAILED };
#define OTA_WITH_SEQUENTIAL_WRITES 0xfffffffeu
const esp_partition_t *esp_ota_get_running_partition(void);
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *);
esp_err_t esp_ota_begin(const esp_partition_t *, size_t, esp_ota_handle_t *);
esp_err_t esp_ota_abort(esp_ota_handle_t);
esp_err_t esp_ota_write(esp_ota_handle_t, const void *, size_t);
esp_err_t esp_ota_end(esp_ota_handle_t);
esp_err_t esp_ota_get_partition_description(const esp_partition_t *, esp_app_desc_t *);
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *);
"""
RUNNER = """
#include <assert.h>
#include <string.h>
#include "esp_ota_ops.h"

extern int32_t lp_update_command(bool, uint32_t, uint8_t, uint32_t,
                                   const uint8_t *, size_t);
extern void lp_update_expire(void);
extern bool lp_update_pending(void);
extern bool lp_update_staged(void);
extern bool lp_update_reserve_restart(bool);
extern void lp_update_release_restart(void);
extern uint8_t lp_platform_identity(uint8_t version[32]);
static bool secure;
static uint32_t epoch = 5;
static int aborts, selects, signature_status;
static int64_t now;
static const esp_partition_t running = { 0x1e0000 }, inactive = { 0x1e0000 };
static esp_app_desc_t installed = { "lanephase-firmware", "0.5.0@a123456789ab", 2 };
static esp_app_desc_t candidate = { "lanephase-firmware", "0.6.0@a123456789ab", 2 };
static const uint8_t data[1024] = { 0xe9, 1, 2 };

bool esp_secure_boot_enabled(void) { return secure; }
uint32_t lp_platform_slot(void) { return inactive.size; }
bool lp_ble_session_ready(uint32_t supplied) { return supplied == epoch; }
int64_t esp_timer_get_time(void) { return now; }
const esp_partition_t *esp_ota_get_running_partition(void) { return &running; }
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *p) {
    assert(p == NULL); return &inactive;
}
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t n, esp_ota_handle_t *out) {
    assert(p == &inactive && n == OTA_WITH_SEQUENTIAL_WRITES);
    *out = 1; return ESP_OK;
}
esp_err_t esp_ota_abort(esp_ota_handle_t h) { assert(h == 1); ++aborts; return ESP_OK; }
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *b, size_t n) {
    assert(h == 1 && b == data && n == sizeof(data)); return ESP_OK;
}
esp_err_t esp_ota_end(esp_ota_handle_t h) {
    assert(h == 1); return signature_status;
}
esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *out) {
    assert(p == &running || p == &inactive);
    *out = p == &running ? installed : candidate;
    return ESP_OK;
}
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p) {
    assert(p == &inactive && signature_status == ESP_OK); ++selects; return ESP_OK;
}

static int command(bool usb, uint32_t session, uint8_t operation, uint32_t value) {
    return lp_update_command(usb, session, operation, value,
        operation == 2 ? data : NULL, operation == 2 ? sizeof(data) : 0);
}

static void stage(void) {
    assert(command(false, epoch, 1, 8192) == ESP_OK);
    assert(lp_update_pending());
    assert(!lp_update_reserve_restart(false) && !lp_update_reserve_restart(true));
    assert(command(false, epoch, 2, 1) == ESP_ERR_INVALID_SIZE);
    assert(command(false, epoch, 3, 0) == ESP_ERR_INVALID_SIZE);
    for (unsigned offset=0; offset<8192; offset+=sizeof(data))
        assert(command(false, epoch, 2, offset) == ESP_OK);
}

int main(void) {
    uint8_t version[32];
    assert(!lp_update_pending());
#if CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT
    const int expected_profile = 1;
    secure = true;
    assert(lp_platform_identity(version) == 0);
    assert(command(false, epoch, 1, 8192) == ESP_ERR_INVALID_STATE);
    secure = false;
#else
    const int expected_profile = 2;
    assert(lp_platform_identity(version) == 0);
    assert(command(false, epoch, 1, 8192) == ESP_ERR_NOT_SUPPORTED);
    secure = true;
#if !CONFIG_SECURE_BOOT
    assert(lp_platform_identity(version) == 0);
    assert(command(false, epoch, 1, 8192) == ESP_ERR_NOT_SUPPORTED);
    return 0;
#endif
#endif
    assert(lp_update_reserve_restart(false));
    assert(command(false, epoch, 1, 8192) == ESP_ERR_INVALID_STATE);
    lp_update_release_restart();
    assert(lp_platform_identity(version) == expected_profile);
    assert(memcmp(version, installed.version, 32) == 0);
    assert(command(false, epoch, 1, 4096) == ESP_ERR_INVALID_SIZE);
    assert(command(false, epoch, 1, 8193) == ESP_ERR_INVALID_SIZE);
    assert(command(false, epoch - 1, 1, sizeof(data)) == ESP_ERR_INVALID_STATE);
    stage();
    assert(command(true, 0, 4, 0) == ESP_ERR_INVALID_STATE && aborts == 0);
    ++epoch;
    lp_update_expire();
    assert(aborts == 1 && command(false, epoch, 3, 0) == ESP_ERR_INVALID_STATE);
    stage();
    now += 30000000LL;
    lp_update_expire();
    assert(aborts == 2 && !lp_update_pending());

    stage();
    signature_status = ESP_ERR_OTA_VALIDATE_FAILED;
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    signature_status = ESP_OK;
    strcpy(candidate.project_name, "unrelated-firmware");
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    strcpy(candidate.project_name, installed.project_name);
    strcpy(candidate.version, "0.6.0@b123456789ab");
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    strcpy(candidate.version, "0.4.99@a123456789ab");
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    strcpy(candidate.version, "0.10.0@a123456789ab");
    candidate.secure_version = 1;
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    candidate.secure_version = 2;
    stage();
    assert(command(false, epoch, 3, 0) == ESP_OK && selects == 1);
    assert(lp_update_staged() && !lp_update_reserve_restart(false));
    assert(lp_update_reserve_restart(true));
    lp_update_release_restart();
    assert(lp_update_staged());
    assert(command(false, epoch, 1, 8192) == ESP_ERR_INVALID_STATE);
    assert(lp_update_pending());
    assert(lp_platform_identity(version) == expected_profile);
    assert(memcmp(version, installed.version, 32) == 0);
    memset(installed.version, 'X', 32);
    assert(lp_platform_identity(version) == 0 && version[0] == 0);
    return 0;
}
"""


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
