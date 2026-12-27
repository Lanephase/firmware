"""Storage and PCAPNG tests do not require a board or ESP-IDF."""
from pathlib import Path
import tempfile
import unittest
import subprocess

ROOT = Path(__file__).resolve().parents[1]


class Logger(unittest.TestCase):
    def test_capture(self):
        with tempfile.TemporaryDirectory() as work:
            for name in ("esp_vfs_fat", "esp_partition", "esp_random", "esp_heap_caps",
                         "esp_timer", "sdkconfig", "lp_controls"):
                (Path(work) / (name + ".h")).touch()
            for source in ("c/logger.c", "pcap_host.c"):
                exe = Path(work) / "check"
                subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                                "-I", work, "-I", ROOT / "main", ROOT / "tests" / source,
                                ROOT / "main/lp_pcap.c", "-o", exe], check=True)
                subprocess.run([exe], cwd=work, check=True)
                if source == "c/logger.c":
                    for mode in ("crash", "recover", "sd"):
                        subprocess.run([exe, mode], cwd=work, check=True)

    def test_wire_clock(self):
        import json
        vectors = json.loads((ROOT.parent / "protocol/receiver-logger.json").read_bytes())["vectors"]
        source = (ROOT / "main/lp_logger.c").read_text()
        def extract(start, end):
            return source[source.index(start):source.index(end, source.index(start))]
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "clock"
            test = """
#include "lp_store.h"
#include <assert.h>
#include <string.h>
#define LP_LOG_RTC 1
#define LP_LOG_SD 0
#define esp_timer_get_time() 2000000
#define store_failed() false
#define store_buffer_capacity() 8192
lp_logger_ui_t store_status(void){return (lp_logger_ui_t){.flash=true,.free_kib=56};}
#define store_ram_used() 0
#define store_ram_active() false
#define store_ram_manual() false
#define store_file(i) ((lp_file_t){0})
static uint8_t work[65],source;
static int64_t delta,synced;
static bool rtc_error;
static uint16_t uncertainty;
static bool lp_media_rtc_write(int64_t s){return s==1704067200;}
""" + extract("typedef struct {", "} prefs_t;") + """} prefs_t;
static prefs_t prefs={.policy={1,1,4,8,0,60}};
static bool save(prefs_t p){prefs=p;return true;}
""" + extract("static int64_t utc(", "static bool valid(") + extract(
                "static bool sync_time(", "static void refresh(") + extract(
                "static size_t status(", "static bool configure(")
            for name in ("sync", "status", "ramStatus"):
                test += f"uint8_t v_{name}[]={{" + ",".join(map(str, vectors[name])) + "};\n"
            test += """
int main(void) {
    assert(!utc(100));
    assert(sync_time(v_sync,2000000));
    assert(status(4000000)==60 && !memcmp(work+5,v_status,sizeof v_status));
    prefs.policy.stop_full=1;
    assert(ram_status(4000000)==65 && !memcmp(work+5,v_ramStatus,sizeof v_ramStatus));
    assert(zone(1711846799999999LL)==60 && zone(1711846800000000LL)==120);
    v_sync[9]=42;
    assert(!sync_time(v_sync,9000000));
    memset(v_sync,0,sizeof v_sync);
    assert(!sync_time(v_sync,9000000));
    assert(utc(4000000)==1704067202123000LL);
}
"""
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", ROOT / "main", "-xc", "-", "-o", exe],
                           input=test, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_board_feature_matrix(self):
        import json
        import sys
        boards = json.loads((ROOT / "images.json").read_bytes())["boards"]
        with tempfile.TemporaryDirectory() as work:
            header = Path(work) / "lp_controls.h"
            for board in boards:
                subprocess.run([sys.executable, ROOT / "scripts/board_contract.py",
                                "header", board["id"], header], check=True)
                settings = header.read_text()
                config = (ROOT / "boards" / (board["id"] + ".defaults")).read_text()
                for key, symbol in (("RTC", "TOUCH_169"), ("SD", "LCD_147")):
                    enabled = int(f"CONFIG_LP_BOARD_WAVESHARE_{symbol}=y" in config)
                    self.assertIn(f"#define LP_LOG_{key} {enabled}", settings)

    def test_usb_grant_and_bounds(self):
        # Exercise the worker functions with a single immutable file. No serial hardware.
        source = (ROOT / "main/lp_logger.c").read_text()
        def extract(start, end):
            return source[source.index(start):source.index(end, source.index(start))]
        code = """
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#define CONFIG_LP_MAX_PACKET_BYTES 2352
#define LP_ENCODED_MAX 2400
typedef struct { uint32_t epoch; uint8_t data[24]; } request_t;
static uint8_t scratch[2048];
static int64_t now;
static int reads, writes;
static bool connected = true;
static bool lp_ble_session_ready(uint32_t epoch) {return connected && epoch==7;}
static bool lp_usb_connected(void) {return true;}
static int64_t esp_timer_get_time(void) {return now;}
static bool store_read(uint32_t id, uint32_t pos, void *p, size_t n) {
    assert(id==52 && pos<2051 && p==scratch);
    assert((pos==0 && n==2048) || (pos==2048 && n==3));
    reads++;
    return true;
}
static bool lp_usb_emit(const uint8_t *p, size_t n, bool ctrl) {
    assert(p && n>0 && ctrl);writes++;return true;
}
""" + extract("static uint64_t get(", "static bool valid(") + extract(
            "#define USB_LOG_CHUNK", "static atomic_bool usb_pending") + extract(
            "static bool usb_granted(", "static size_t process(") + """
size_t lp_encode_usb_log(uint8_t *out,size_t cap,uint32_t id,uint32_t pos,const uint8_t *data,size_t n) {
    assert(out && cap>=n && id==42 && (pos==0 || pos==2048) && data==scratch);
    return n;
}
int main(void) {
    request_t r={.epoch=7,.data={42}};
    usb_read(r);assert(!reads);
    grant.file=52;grant.bytes=2051;grant.epoch=7;grant.expires=100;
    grant.token[15]=33;
    usb_read(r);assert(!reads);
    r.data[23]=33;
    r.epoch=6;usb_read(r);assert(!reads);
    r.epoch=7;connected=false;usb_read(r);assert(!reads);
    connected=true;now=100;usb_read(r);assert(!reads);
    now=99;usb_read(r);assert(reads==1 && writes==1);
    now=101;r.data[5]=8;usb_read(r);assert(reads==2 && writes==2);
    r.data[4]=3;usb_read(r);assert(reads==2);
    memset(&r.data[4],0xff,4);usb_read(r);assert(reads==2);
}
"""
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "usb"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-xc", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True)
