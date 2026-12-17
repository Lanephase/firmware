"""Compile the portable UI state reducer independently of ESP-IDF and LVGL."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

FIRMWARE = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <assert.h>
#include "model.h"
#include "status_light.h"

int main(void)
{
    assert(lp_status_light(LP_SCREEN_READY, false) == 0x00000a);
    assert(lp_status_light(LP_SCREEN_PAIRING, false) == 0x100010);
    assert(lp_status_light(LP_SCREEN_CONNECTED, false) == 0x001400);
    assert(lp_status_light(LP_SCREEN_NO_DATA, false) == 0x000909);
    assert(lp_status_light(LP_SCREEN_RECEIVING, false) == 0x160800);
    assert(lp_status_light(LP_SCREEN_VERIFYING, false) == 0x160800);
    assert(lp_status_light(LP_SCREEN_ROLLBACK, false) == 0x160000);
    assert(lp_status_light(LP_SCREEN_REJECTED, true) == 0);
    // A held BOOT strap or a press carried into a new screen cannot confirm pairing.
    lp_ui_key_t key = {0};
    assert(lp_ui_key_poll(&key, true, 0) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 1500) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 1540) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, true, 1600) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 1700) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 1740) == LP_PRESS_SHORT);
    assert(lp_ui_key_poll(&key, false, 1800) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, true, UINT32_MAX-900) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 100) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 140) == LP_PRESS_LONG);
    assert(lp_ui_key_poll(&key, true, 200) == LP_PRESS_NONE);
    key = (lp_ui_key_t){0};
    assert(lp_ui_key_poll(&key, true, 400) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 2400) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 2440) == LP_PRESS_NONE);
    assert(lp_ui_key_menu(LP_ACTION_INFO, LP_PRESS_SHORT));
    assert(lp_ui_key_menu(LP_ACTION_PAIR, LP_PRESS_LONG));
    assert(!lp_ui_key_menu(LP_ACTION_PAIR, LP_PRESS_SHORT));
    assert(!lp_ui_key_menu(LP_ACTION_RESTART, LP_PRESS_LONG));
    assert(!lp_ui_key_menu(LP_ACTION_CANCEL_PAIR, LP_PRESS_LONG));
    assert(!lp_ui_key_menu(LP_ACTION_INFO, LP_PRESS_NONE));
    assert(lp_ui_key_poll(&key, true, 2500) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 7600) == LP_PRESS_NONE);
    assert(lp_ui_key_poll(&key, false, 7650) == LP_PRESS_NONE);
    // Existing devices persist these IDs across upgrades.
    const char *tags[] = {"en", "de", "fr", "es", "nl", "pt", "pl"};
    for (unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); ++i) {
        lp_language_t id = lp_language_decode((const uint8_t *)tags[i]);
        assert(id == i + 1);
        assert(lp_language_at(lp_language_index(id)) == id);
    }
    assert(lp_language_decode((const uint8_t *)"xx") == LP_LANG_UNSET);
    assert(lp_ui_first_run(LP_SCREEN_READY, true) == LP_SCREEN_LANGUAGE);
    assert(lp_ui_first_run(LP_SCREEN_READY, false) == LP_SCREEN_READY);
    assert(lp_ui_first_run(LP_SCREEN_WAITING, true) == LP_SCREEN_LANGUAGE);
    assert(lp_ui_first_run(LP_SCREEN_USB_REQUIRED, true) == LP_SCREEN_LANGUAGE);
    assert(lp_ui_first_run(LP_SCREEN_PAIRING, true) == LP_SCREEN_PAIRING);
    assert(lp_ui_first_run(LP_SCREEN_ERROR, true) == LP_SCREEN_ERROR);
    assert(lp_ui_first_run(LP_SCREEN_VERIFYING, true) == LP_SCREEN_VERIFYING);
    assert(lp_ui_action(LP_SCREEN_LANGUAGE, true) == LP_ACTION_NONE);
    lp_ui_state_t state = {0};
    assert(lp_ui_screen(&state, false, 0) == LP_SCREEN_BOOT);

    state.pairing = (lp_ui_pairing_t){
        .link = LP_LINK_PAIRING, .code_visible = true, .deadline_ms = 30000,
    };
    assert(lp_ui_seconds_left(29999, 30000) == 1);
    assert(lp_ui_seconds_left(UINT32_MAX - 499, 500) == 1);
    assert(lp_ui_screen(&state, false, 29000) == LP_SCREEN_PAIRING);
    assert(lp_ui_screen(&state, false, 30000) == LP_SCREEN_EXPIRED);
    state.pairing.code_visible = false;
    assert(lp_ui_screen(&state, false, 1000) == LP_SCREEN_SECURING);
    assert(lp_ui_action(LP_SCREEN_PAIRING, true) == LP_ACTION_CANCEL_PAIR);
    assert(lp_ui_action(LP_SCREEN_PAIRING, false) == LP_ACTION_NONE);
    assert(lp_ui_action(LP_SCREEN_USB_REQUIRED, true) == LP_ACTION_INFO);
    state.pairing.link = LP_LINK_USB_OPEN;
    assert(lp_ui_screen(&state, false, 29000) == LP_SCREEN_USB_OPEN);
    assert(lp_ui_screen(&state, false, 30000) == LP_SCREEN_USB_REQUIRED);
    assert(lp_ui_action(LP_SCREEN_USB_OPEN, true) == LP_ACTION_NONE);
    assert(lp_ui_action(LP_SCREEN_READY, true) == LP_ACTION_PAIR);

    state.pairing.link = LP_LINK_CONNECTED;
    assert(lp_ui_screen(&state, false, 0) == LP_SCREEN_NO_DATA);
    state.packets_per_second = 42;
    assert(lp_ui_screen(&state, false, 0) == LP_SCREEN_CONNECTED);
    assert(lp_ui_screen(&state, true, 0) == LP_SCREEN_INFO);

    state.ota = LP_OTA_RECEIVING;
    assert(lp_ui_screen(&state, true, 0) == LP_SCREEN_RECEIVING);
    assert(lp_ui_action(LP_SCREEN_RECEIVING, true) == LP_ACTION_NONE);
    state.ota = LP_OTA_VERIFYING;
    assert(lp_ui_screen(&state, true, 0) == LP_SCREEN_VERIFYING);
    assert(lp_ui_action(LP_SCREEN_VERIFYING, true) == LP_ACTION_NONE);
    state.ota = LP_OTA_STAGED;
    assert(lp_ui_screen(&state, true, 0) == LP_SCREEN_STAGED);
    assert(lp_ui_action(LP_SCREEN_STAGED, true) == LP_ACTION_RESTART);
    state.ota = LP_OTA_BOOTING;
    assert(lp_ui_screen(&state, true, 0) == LP_SCREEN_BOOTING);
    state.ota = LP_OTA_ROLLBACK;
    assert(lp_ui_screen(&state, false, 0) == LP_SCREEN_ROLLBACK);
    state.ota = LP_OTA_REJECTED;
    assert(lp_ui_screen(&state, false, 0) == LP_SCREEN_REJECTED);
    assert(lp_ui_progress(1, 0) == 0);
    assert(lp_ui_progress(UINT32_MAX / 2, UINT32_MAX) == 49);
    assert(lp_ui_progress(UINT32_MAX, 5) == 100);
}
"""


class UiStateTests(unittest.TestCase):
    def test_device_events_select_screens_and_safe_actions(self):
        with tempfile.TemporaryDirectory() as work:
            source = Path(work) / "test.c"
            binary = Path(work) / "ui-test"
            source.write_text(PROGRAM)
            subprocess.run([sys.executable, str(FIRMWARE / "scripts/ui_catalog.py"),
                            "--out", work], check=True)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", work, "-I", str(FIRMWARE / "main/ui"), str(source),
                 str(FIRMWARE / "main/ui/model.c"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)
