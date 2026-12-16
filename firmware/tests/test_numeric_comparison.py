"""Run the actual host callbacks against deterministic clock and SMP doubles."""

import subprocess
import tempfile
import unittest
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1] / "main/lp_ble.c"

STUBS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>

#define BLE_SM_IOACT_NUMCMP 4
#define LP_BLE_INVALID_CONN_HANDLE UINT16_MAX
struct ble_npl_event { int unused; };
struct ble_sm_io { int action, numcmp_accept; };
typedef uint32_t ble_npl_time_t;
static uint32_t pending_comparison, enrollment_timer;
static _Atomic uint32_t comparison_reply;
static uint16_t enrollment_conn_handle = 7, conn_handle = 7;
static bool comparison_approved, expired, cancelled;
static int64_t now, enrollment_deadline_us = 30000;
static int calls, result, published;
static bool enrollment_pending(void) { return pending_comparison != 0; }
static int64_t esp_timer_get_time(void) { return now; }
static void cancel_enrollment(bool timeout) {
    expired = timeout;
    cancelled = true;
    comparison_approved = false;
    pending_comparison = 0;
}
static uint32_t ble_npl_time_ms_to_ticks32(uint32_t ms) { return ms / 10; }
static void ble_npl_callout_reset(uint32_t *timer, uint32_t ticks) { *timer = ticks; }
static int ble_sm_inject_io(uint16_t handle, struct ble_sm_io *input) {
    assert(handle == 7 && input->action == BLE_SM_IOACT_NUMCMP);
    calls++;
    result = input->numcmp_accept;
    return 0;
}
static void publish_pairing(void) { published++; }
"""

CHECKS = r"""
int main(void) {
    pending_comparison = 42;
    now = 29999;
    on_enrollment_timeout(NULL);
    assert(enrollment_timer == 1 && !expired);
    comparison_reply = 41 * 2 + 1;
    on_comparison(NULL);
    assert(!calls && pending_comparison == 42);
    conn_handle = 8;
    comparison_reply = 85;
    on_comparison(NULL);
    assert(!calls);
    conn_handle = 7;
    comparison_reply = 84;
    on_comparison(NULL);
    assert(calls == 1 && !result && cancelled && !comparison_approved);
    pending_comparison = 43;
    now = 30000;
    comparison_reply = 87;
    on_comparison(NULL);
    assert(expired && calls == 1 && !comparison_approved);
    pending_comparison = 44;
    now = 0;
    comparison_reply = 89;
    on_comparison(NULL);
    assert(calls == 2 && result && comparison_approved && published == 1);
    comparison_reply = 89;
    on_comparison(NULL);
    assert(calls == 2);
}
"""


class NumericComparisonTests(unittest.TestCase):
    def test_scoped_touch_confirmation(self):
        code = SOURCE.read_text()
        callbacks = code[code.index("static void on_enrollment_timeout("):
                         code.index("void lp_ble_compare(")]
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / "comparison"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-x", "c", "-", "-o", str(binary)], check=True,
                           input=STUBS + callbacks + CHECKS, text=True)
            subprocess.run([str(binary)], check=True)
