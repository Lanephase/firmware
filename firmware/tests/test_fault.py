"""Warm-reset record integrity, torn-write and saturation checks."""
from pathlib import Path
import tempfile
import subprocess
import unittest


class BootFault(unittest.TestCase):
    def test_retention(self):
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "fault"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", Path(__file__).resolve().parents[1] / "main", "-xc", "-", "-o", exe],
                           input="""
#include "boot_fault.h"
#include <assert.h>
int main(void) {
    volatile lp_retained_t slot = {0};
    assert(!lp_fault_valid(&slot));
    lp_fault_write(&slot,(lp_fault_t){.step=12,.error=257,.largest=1024});
    assert(lp_fault_valid(&slot) && slot.fault.count == 1);
    lp_fault_write(&slot,(lp_fault_t){.step=255,.line=92});
    assert(lp_fault_valid(&slot) && slot.fault.count == 2 && slot.fault.largest == 0);
    slot.fault.line ^= 1;
    assert(!lp_fault_valid(&slot));
    lp_fault_write(&slot,(lp_fault_t){.step=1});
    assert(slot.fault.count == 1);
    slot.fault.count = UINT32_MAX;
    slot.check = lp_fault_check(slot.fault);
    lp_fault_write(&slot,(lp_fault_t){.step=3});
    assert(slot.fault.count == UINT32_MAX);
    slot.valid = 0;
    assert(!lp_fault_valid(&slot));
}
""", text=True, check=True)
            subprocess.run([exe], check=True)

    def test_driver_verification_and_recovery(self):
        # Exercise the actual boot decision with a fake clock and ESP-IDF calls.
        platform = (Path(__file__).resolve().parents[1] / "main/platform.c").read_text()
        logic = platform[platform.index("static bool ota_pending_verification("):
                         platform.index("void app_main(")]
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "boot"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable",
                            "-xc", "-", "-o", exe], input="""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <setjmp.h>
typedef int esp_err_t, esp_ota_img_states_t;
typedef struct { int link; } lp_ui_pairing_t;
typedef struct { void (*callback)(void*); const char *name; } esp_timer_create_args_t;
enum { ESP_OK, ESP_FAIL, ESP_OTA_IMG_PENDING_VERIFY, LP_LINK_ERROR };
static int startup_step, pending, mark_error, ready_at, now, confirmed, step_failed;
static int rolled, remembered, stats_timer, recovery;
static jmp_buf reboot;
static void lp_logger_init(void) {}
static void statistics_tick(void *p) {(void)p;}
#define ESP_RETURN_ON_ERROR(call,tag,msg) do { if (startup_step == step_failed) return ESP_FAIL; } while(0)
#define esp_ota_get_state_partition(p,s) (*(s)=pending,ESP_OK)
#define esp_ota_mark_app_invalid_rollback_and_reboot() (++rolled)
#define esp_restart() longjmp(reboot,1)
#define esp_timer_get_time() now
#define pdMS_TO_TICKS(t) (t)
#define portMAX_DELAY -1
#define vTaskDelay(t) do { if ((t)<0) longjmp(reboot,2); now+=(t)*1000; } while(0)
#define lp_ble_host_ready() (now>=ready_at)
#define esp_ota_mark_app_valid_cancel_rollback() mark_error
#define lp_ui_confirm_ota() (++confirmed)
#define remember_fault(e) (++remembered)
#define lp_ui_pairing_changed(x) ((void)(x))
""" + logic + """
int main(void) {
    (void)stats_timer;
    pending = ESP_OTA_IMG_PENDING_VERIFY;
    ready_at = 120000;
    assert(lp_platform_start()==ESP_OK && confirmed==1 && now==ready_at);
    ready_at = 9000000;
    if (!setjmp(reboot)) { lp_platform_start(); assert(0); }
    assert(now==5120000 && rolled==1 && confirmed==1);
    ready_at = 0;
    mark_error = ESP_FAIL;
    if (!setjmp(reboot)) { lp_platform_start(); assert(0); }
    assert(rolled==2 && confirmed==1);
    step_failed = 12;
    if (!setjmp(reboot)) { lp_platform_start(); assert(0); }
    assert(rolled==3 && !recovery);
    pending = 0;
    step_failed = 10;
    if (!setjmp(reboot)) { lp_platform_start(); assert(0); }
    assert(rolled==3 && !recovery);
    step_failed = 12;
    assert(lp_platform_start()==ESP_FAIL && recovery && rolled==3 && remembered==5);
}
""", text=True, check=True)
            subprocess.run([exe], check=True, timeout=5)
