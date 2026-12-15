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

int main(void)
{
    // Existing devices persist these IDs across upgrades.
    const char *tags[] = {"en", "de", "fr", "es", "nl", "pt", "pl"};
    for (unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); ++i) {
        cits_language_t id = cits_language_decode((const uint8_t *)tags[i]);
        assert(id == i + 1);
        assert(cits_language_at(cits_language_index(id)) == id);
    }
    assert(cits_language_decode((const uint8_t *)"xx") == CITS_LANG_UNSET);
    assert(cits_ui_first_run(CITS_SCREEN_READY, true) == CITS_SCREEN_LANGUAGE);
    assert(cits_ui_first_run(CITS_SCREEN_READY, false) == CITS_SCREEN_READY);
    assert(cits_ui_first_run(CITS_SCREEN_WAITING, true) == CITS_SCREEN_LANGUAGE);
    assert(cits_ui_first_run(CITS_SCREEN_USB_REQUIRED, true) == CITS_SCREEN_LANGUAGE);
    assert(cits_ui_first_run(CITS_SCREEN_PAIRING, true) == CITS_SCREEN_PAIRING);
    assert(cits_ui_first_run(CITS_SCREEN_ERROR, true) == CITS_SCREEN_ERROR);
    assert(cits_ui_first_run(CITS_SCREEN_VERIFYING, true) == CITS_SCREEN_VERIFYING);
    assert(cits_ui_action(CITS_SCREEN_LANGUAGE, true) == CITS_ACTION_NONE);
    cits_ui_state_t state = {0};
    assert(cits_ui_screen(&state, false, 0) == CITS_SCREEN_BOOT);

    state.pairing = (cits_ui_pairing_t){
        .link = CITS_LINK_PAIRING, .code_visible = true, .deadline_ms = 30000,
    };
    assert(cits_ui_seconds_left(29999, 30000) == 1);
    assert(cits_ui_seconds_left(UINT32_MAX - 499, 500) == 1);
    assert(cits_ui_screen(&state, false, 29000) == CITS_SCREEN_PAIRING);
    assert(cits_ui_screen(&state, false, 30000) == CITS_SCREEN_EXPIRED);
    state.pairing.code_visible = false;
    assert(cits_ui_screen(&state, false, 1000) == CITS_SCREEN_SECURING);
    assert(cits_ui_action(CITS_SCREEN_PAIRING, true) == CITS_ACTION_CANCEL_PAIR);
    assert(cits_ui_action(CITS_SCREEN_PAIRING, false) == CITS_ACTION_NONE);
    assert(cits_ui_action(CITS_SCREEN_USB_REQUIRED, true) == CITS_ACTION_INFO);
    state.pairing.link = CITS_LINK_USB_OPEN;
    assert(cits_ui_screen(&state, false, 29000) == CITS_SCREEN_USB_OPEN);
    assert(cits_ui_screen(&state, false, 30000) == CITS_SCREEN_USB_REQUIRED);
    assert(cits_ui_action(CITS_SCREEN_USB_OPEN, true) == CITS_ACTION_NONE);
    assert(cits_ui_action(CITS_SCREEN_READY, true) == CITS_ACTION_PAIR);

    state.pairing.link = CITS_LINK_CONNECTED;
    assert(cits_ui_screen(&state, false, 0) == CITS_SCREEN_NO_DATA);
    state.packets_per_second = 42;
    assert(cits_ui_screen(&state, false, 0) == CITS_SCREEN_CONNECTED);
    assert(cits_ui_screen(&state, true, 0) == CITS_SCREEN_INFO);

    state.ota = CITS_OTA_RECEIVING;
    assert(cits_ui_screen(&state, true, 0) == CITS_SCREEN_RECEIVING);
    assert(cits_ui_action(CITS_SCREEN_RECEIVING, true) == CITS_ACTION_NONE);
    state.ota = CITS_OTA_VERIFYING;
    assert(cits_ui_screen(&state, true, 0) == CITS_SCREEN_VERIFYING);
    assert(cits_ui_action(CITS_SCREEN_VERIFYING, true) == CITS_ACTION_NONE);
    state.ota = CITS_OTA_STAGED;
    assert(cits_ui_screen(&state, true, 0) == CITS_SCREEN_STAGED);
    assert(cits_ui_action(CITS_SCREEN_STAGED, true) == CITS_ACTION_RESTART);
    state.ota = CITS_OTA_BOOTING;
    assert(cits_ui_screen(&state, true, 0) == CITS_SCREEN_BOOTING);
    state.ota = CITS_OTA_ROLLBACK;
    assert(cits_ui_screen(&state, false, 0) == CITS_SCREEN_ROLLBACK);
    state.ota = CITS_OTA_REJECTED;
    assert(cits_ui_screen(&state, false, 0) == CITS_SCREEN_REJECTED);
    assert(cits_ui_progress(1, 0) == 0);
    assert(cits_ui_progress(UINT32_MAX / 2, UINT32_MAX) == 49);
    assert(cits_ui_progress(UINT32_MAX, 5) == 100);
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
