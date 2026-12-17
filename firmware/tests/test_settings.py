"""Run the production settings codec and persistence logic against in-memory NVS."""

import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CONTRACT = json.loads((ROOT.parent / "protocol/receiver-settings.json").read_text())
EXTENSION = json.loads((ROOT.parent / "protocol/receiver-settings-extension.json").read_text())

RUNNER = r'''
#include <assert.h>
#include <string.h>
#include "settings.h"
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define portMAX_DELAY 1
#define xSemaphoreCreateMutex() 1
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
typedef int SemaphoreHandle_t;
typedef int esp_timer_handle_t;
typedef int nvs_handle_t;
typedef int esp_err_t;
typedef struct {void (*callback)(void *); const char *name;} esp_timer_create_args_t;
#define esp_timer_create(a,b) ((void)(a), (void)(b), 0)
#define esp_timer_start_once(a,b) 0
#define esp_restart() assert(0)
static int commits, marker, erased;
static bool busy, failed, present, screen = true;
static uint8_t blob[9];
#if CONFIG_LP_WAVESHARE_147_STATUS_LIGHT
static uint8_t extended_blob[10];
static bool extended_present;
#endif
static int nvs_open(const char *name, int mode, int *h) {
    (void)mode; *h = strcmp(name, "lp-control") == 0 ? 1 : 2; return 0;
}
#define nvs_close(h) ((void)0)
#define nvs_erase_all(h) (++erased,0)
#define nvs_commit(h) (++commits,0)
static int nvs_erase_key(int h, const char *k) {
    assert(h==1);
#if CONFIG_LP_WAVESHARE_147_STATUS_LIGHT
    if (!strcmp(k,"prefs-v2")) { extended_present=false; return 0; }
#endif
    if (!strcmp(k,"reset")) marker=0; else present=false;
    return 0;
}
static int nvs_get_blob(int h, const char *k, void *b, size_t *n) {
#if CONFIG_LP_WAVESHARE_147_STATUS_LIGHT
    if (!strcmp(k,"prefs-v2")) {
        assert(h==1 && *n==sizeof(extended_blob));
        if(!extended_present) return 1;
        memcpy(b,extended_blob,*n); return 0;
    }
#endif
    assert(h==1 && !strcmp(k,"prefs-v1") && *n==sizeof(blob));
    if(!present) return 1;
    memcpy(b,blob,*n); return 0;
}
static int nvs_set_blob(int h, const char *k, const void *b, size_t n) {
#if CONFIG_LP_WAVESHARE_147_STATUS_LIGHT
    if (!strcmp(k,"prefs-v2")) {
        assert(h==1 && n==sizeof(extended_blob));
        if(failed) return 2;
        memcpy(extended_blob,b,n); extended_present=true; return 0;
    }
#endif
    assert(h==1 && !strcmp(k,"prefs-v1") && n==sizeof(blob));
    if(failed) return 2;
    memcpy(blob,b,n); present=true; return 0;
}
#define nvs_get_u8(h,k,v) (marker ? (*(v)=marker,0):1)
#define nvs_set_u8(h,k,v) (marker=(v),0)
bool lp_update_pending(void){return busy;}
bool lp_update_staged(void){return false;}
bool lp_update_reserve_restart(bool only){(void)only; return !busy;}
void lp_update_release_restart(void){}
void lp_settings_counts(uint32_t c[6]){for(int i=0;i<6;i++) c[i]=i+1;}
#include "settings.c"
bool lp_ui_has_display(void){return screen;}
bool lp_ui_has_backlight(void){return screen;}
bool lp_ui_has_touch(void){return screen;}
bool lp_ui_has_status_light(void){return screen && CONFIG_LP_WAVESHARE_147_STATUS_LIGHT;}
int lp_language_index(lp_language_t id){return id > 0 && id <= 7 ? id-1 : -1;}
int main(void){
    assert(lp_settings_init());
    uint8_t readback[40];
    lp_settings_rate(42);
    assert(lp_settings_write(touchSave,sizeof(touchSave)));
    assert(lp_settings_read(readback) && !memcmp(readback,touchRead,sizeof(readback)));
    assert(!lp_settings_write(touchSave,sizeof(touchSave))); // stale revision
    touchSave[3]=2;
    assert(lp_settings_write(touchSave,sizeof(touchSave)) && commits==1);
    for(unsigned i=0;i<sizeof(touchSave);++i){
        uint8_t old=touchSave[i]; touchSave[i]=255;
        assert(!lp_settings_write(touchSave,sizeof(touchSave))); touchSave[i]=old;
        assert(!lp_settings_write(touchSave,i));
    }
    screen=false;
    assert(lp_settings_read(readback) && readback[2]==28);
    assert(!lp_settings_write(touchSave,sizeof(touchSave)));
    screen=true;
    touchSave[7]=30; failed=true;
    assert(!lp_settings_write(touchSave,sizeof(touchSave)));
    assert(lp_settings_get().brightness==80 && lp_settings_get().revision==2);
    failed=false;
    state.brightness=10; assert(lp_settings_init() && lp_settings_get().brightness==80);
    busy=true; assert(!lp_settings_write(touchRestart,7)); assert(!lp_settings_command(3));
    busy=false; assert(lp_settings_write(touchRestart,7)); assert(!lp_settings_command(2));
    assert(!marker);
    restarting=false;
    touchSave[7]=80;
    for(unsigned i=0; i<3; ++i) {
        touchSave[3]=2+i;
        touchSave[8]=i==1 ? 30 : 0;
        touchSave[9]=i==0 ? 120 : 0;
        assert(lp_settings_write(touchSave,sizeof(touchSave)));
        state.dim=30; state.sleep=60;
        assert(lp_settings_init() && lp_settings_read(readback));
        assert(readback[3]==3+i && !memcmp(readback+7,touchSave+7,5));
    }
    assert(lp_settings_command(2) && marker==2);
    assert(lp_settings_init() && lp_settings_forgetting() && present && !erased);
    assert(lp_settings_forgot() && !marker);
    restarting=false; assert(lp_settings_command(3) && marker==3);
    assert(lp_settings_init() && !present && erased==2 && lp_settings_forgetting());
    assert(lp_settings_forgot() && !marker);
}
'''

EXTENSION_RUNNER = r'''
int main(void) {
    // Load the legacy record through the new firmware before the first v2 write.
    const uint8_t legacy[9] = {80,15,120,6,0,1,0,0,0};
    memcpy(blob, legacy, sizeof(blob));
    present = true;
    lp_settings_rate(42);
    assert(lp_settings_init());
    assert(lp_settings_get().brightness == 80 && lp_settings_get().status_light);
    assert(!lp_settings_write(lightSave, sizeof(lightSave)));
    assert(lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(!lp_settings_write_extension(lightSave, sizeof(lightSave)));
    uint8_t latest[42];
    assert(lp_settings_read_extension(latest) && !memcmp(latest, lightRead, sizeof(latest)));
    state.status_light = true;
    assert(lp_settings_init() && !lp_settings_get().status_light);
    uint8_t old_read[40];
    assert(lp_settings_read(old_read) && old_read[0] == 1 && old_read[3] == 2);
    uint8_t old_save[12] = {1,3,0,2,0,0,0,60,15,120,6,0};
    assert(lp_settings_write(old_save, sizeof(old_save)) && !lp_settings_get().status_light);
    lightSave[3] = 3;
    lightSave[12] = 1;
    failed = true;
    assert(!lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(!lp_settings_get().status_light && lp_settings_get().revision == 3);
    failed = false;
    busy = true;
    assert(!lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(lp_settings_read_extension(latest) && latest[40] == 0 && latest[41] == 0);
    busy = false;
    assert(lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(lp_settings_get().status_light);
    assert(lp_settings_command(3));
    assert(lp_settings_init() && !present && !extended_present);
}
'''


class SettingsTests(unittest.TestCase):
    def run_wire_and_storage(self, extended):
        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            (folder / "freertos").mkdir()
            for header in ("sdkconfig", "esp_system", "esp_timer", "nvs",
                           "freertos/FreeRTOS", "freertos/semphr"):
                (folder / (header + ".h")).touch()
            schema = EXTENSION if extended else CONTRACT
            vectors = "".join(f'unsigned char {name}[]={{' + ','.join(map(str, data)) + '};\n'
                              for name, data in schema["vectors"].items())
            subprocess.run(["python3", str(ROOT / "scripts/board_contract.py"), "header",
                            "waveshare-c5-touch-lcd-169", str(folder / "lp_controls.h")], check=True)
            program = RUNNER if not extended else RUNNER.split("int main(void)", 1)[0] + EXTENSION_RUNNER
            (folder / "test.c").write_text(vectors + program)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-DCONFIG_LP_UI=1", "-DLP_SETTINGS_BOARD=3", "-DLP_SETTINGS_FLAGS=127",
                            f"-DCONFIG_LP_WAVESHARE_147_STATUS_LIGHT={int(extended)}",
                            "-I.", "-I", str(ROOT / "main"), "test.c", "-o", "test"], cwd=folder, check=True)
            subprocess.run([str(folder / "test")], cwd=folder, check=True)

    def test_wire_and_storage(self):
        self.run_wire_and_storage(False)

    def test_extension_wire_and_legacy_storage_migration(self):
        self.run_wire_and_storage(True)

    def test_profiles(self):
        boards = json.loads((ROOT / "images.json").read_text())["boards"]
        self.assertEqual(len({b["settings"]["code"] for b in boards}), len(boards))
        for board in boards:
            settings = board["settings"]
            self.assertEqual(settings["version"], CONTRACT["version"])
            self.assertTrue(1 <= settings["code"] <= 255)
            defaults = (ROOT / "boards" / (board["id"] + ".defaults")).read_text()
            flags = 28
            if "CONFIG_LP_BOARD_WAVESHARE_TOUCH_169=y" in defaults:
                flags = 127
            elif "CONFIG_LP_BOARD_WAVESHARE_LCD_147=y" in defaults:
                flags = 61
            self.assertEqual(settings["flags"], flags)
        for i, lang in enumerate(CONTRACT["languages"], 1):
            self.assertEqual(json.loads((ROOT / "main/ui/locales" / (lang + ".json")).read_text())["id"], i)
