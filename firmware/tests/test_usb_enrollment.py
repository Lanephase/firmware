"""Run the real USB-armed NimBLE connection path against a fake controller."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class UsbEnrollment(unittest.TestCase):
    def test_usb_window(self):
        src = (Path(__file__).parents[1] / "main/lp_ble.c").read_text()
        def extract(start, end):
            i = src.index(start)
            return src[i:src.index(end, i)]
        code = """
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#define LP_BLE_INVALID_CONN_HANDLE UINT16_MAX
#define BLE_HS_EALREADY 2
#define BLE_ERR_REM_USER_CONN_TERM 19
""" + extract("enum enrollment_mode {", "/* ESP-IDF") + """
static enum enrollment_mode enrollment_mode;
static int64_t now, enrollment_deadline_us;
static bool display_passkey = true, notify_enabled, link_secured, owner;
static uint16_t conn_handle, enrollment_conn_handle;
static unsigned requests, rejects, expired;
static struct { bool sm_mitm; } ble_hs_cfg;
static int64_t esp_timer_get_time(void) { return now; }
static void cancel_enrollment(bool timeout) { expired += timeout; enrollment_mode = ENROLLMENT_CLOSED; }
static void publish_pairing(void) {}
static int ble_gap_security_initiate(uint16_t h) { assert(h == 7); ++requests; return 0; }
static int ble_gap_terminate(uint16_t h, int why) { assert(h == 7 && why == 19); ++rejects;return 0; }
static void refresh_link_stats(uint16_t h) { assert(h == 7); }
#define ble_gap_conn_find(h,d) 0
#define lp_ble_owner_is(p) owner
#define lp_ble_peer_bonded(p) owner
#define advertise() ((void)0)
""" + extract("static enum enrollment_mode take_enrollment(", "static int settings_access") + """
static int connect_peer(void) {
    struct event { struct { int status; uint16_t conn_handle; } connect; } e = {{0,7}}, *event=&e;
    int rc;
""" + extract("case BLE_GAP_EVENT_CONNECT: {", "case BLE_GAP_EVENT_PASSKEY_ACTION:").split(":",1)[1] + """
}
int main(void) {
    enrollment_mode = ENROLLMENT_OVER_USB;
    enrollment_deadline_us = 100;
    now = 99;
    connect_peer();
    assert(requests == 1 && !rejects && enrollment_conn_handle == 7 && ble_hs_cfg.sm_mitm);
    assert(enrollment_mode == ENROLLMENT_CLOSED);
    connect_peer();
    assert(rejects == 1 && requests == 1);
    enrollment_mode = ENROLLMENT_OVER_USB;
    now = 100;
    connect_peer();
    assert(expired == 1 && rejects == 2 && requests == 1);
    owner = true;
    connect_peer();
    assert(requests == 2 && rejects == 2);
    owner = false;
    display_passkey = false;
    enrollment_mode = ENROLLMENT_OVER_USB;
    now = 0;
    connect_peer();
    assert(!ble_hs_cfg.sm_mitm && requests == 3 && rejects == 2);
}
"""
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "usb"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-xc", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True)
