/* Optional ESP32-C5 Lab instrumentation. The ABI is private and pinned by
 * archive hash. The two 27-bit channels and the status bit have no assumed
 * physical units. Never call phy_set_cca (the radio's detection threshold). */
#include "sdkconfig.h"
#include "lp_cca.h"
#include "platform.h"
#include "esp_mac.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include <string.h>

extern void phy_set_cca_cnt(uint32_t window, uint32_t start);
extern uint32_t phy_get_cca_cnt(uint32_t counters[2]);
#if CONFIG_LP_CCA_CALIBRATED
#include "lp_cca_profile.h"
extern bool lp_rs_cbr_sample(uint32_t sequence, uint32_t busy_us, int64_t end_us);
_Static_assert(CONFIG_LP_RX_FREQUENCY_MHZ == LP_CCA_MHZ, "Wrong calibration channel");
_Static_assert(CONFIG_LP_CCA_WINDOW == LP_CCA_TICKS, "Wrong calibration window");
#endif

_Static_assert((CONFIG_LP_RX_FREQUENCY_MHZ - 5860) % 10 == 0, "Invalid CCA channel");

static uint8_t device[6];
static uint32_t sequence, armed;
static int64_t started;
static esp_timer_handle_t probe;

static void put32(uint8_t *dst, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) dst[i] = (uint8_t)(value >> (8 * i));
}

static void report(uint32_t elapsed, uint32_t before, uint32_t after,
                   const uint32_t counts[2], uint32_t busy) {
    uint8_t raw[44] = { 'C', 'T', 'G', '1', 1, 0x41, 40, 0 };
    put32(raw + 8, sequence);
    put32(raw + 12, elapsed);
    put32(raw + 16, CONFIG_LP_CCA_WINDOW);
    put32(raw + 20, counts[0]);
    put32(raw + 24, counts[1]);
    put32(raw + 28, busy);
    memcpy(raw + 32, device, sizeof(device));
    raw[38] = (CONFIG_LP_RX_FREQUENCY_MHZ - 5860) / 10;
    raw[39] = (uint8_t)(before | (after << 1));
    put32(raw + 40, esp_rom_crc32_le(0, raw, 40));
    // Fixed small COBS record. Diagnostic output never goes over BLE.
    uint8_t frame[LP_CCA_RECORD_SIZE];
    size_t code = 0, pos = 1;
    for (size_t i = 0; i < sizeof(raw); ++i) {
        if (raw[i]) frame[pos++] = raw[i];
        else { frame[code] = (uint8_t)(pos - code); code = pos++; }
    }
    frame[code] = (uint8_t)(pos - code);
    frame[pos++] = 0;
    lp_usb_cca_report(frame);
}

static void sample(void *arg) {
    (void)arg;
    uint32_t counts[2], scratch[2];
    const int64_t now = esp_timer_get_time();
    const int64_t interval = now - started;
    const uint32_t before = armed;
    const uint32_t after = phy_get_cca_cnt(counts);
    phy_set_cca_cnt(CONFIG_LP_CCA_WINDOW, 1);
    started = esp_timer_get_time();
    armed = phy_get_cca_cnt(scratch);
    ++sequence;
    uint32_t busy = UINT32_MAX;
#if CONFIG_LP_CCA_CALIBRATED
    if (interval >= 98000 && interval <= 102000 && before != after &&
        after == LP_CCA_DONE && memcmp(device, lp_cca_device, 6) == 0) {
        const double raw = counts[LP_CCA_CHANNEL];
        const double estimate = raw * LP_CCA_GAIN + LP_CCA_OFFSET;
        if (raw >= LP_CCA_MIN && raw <= LP_CCA_MAX && estimate >= -5000 && estimate <= 105000) {
            const double upper = estimate + LP_CCA_MARGIN;
            const uint32_t value = upper >= 100000 ? 100000 : upper <= 0 ? 0 : (uint32_t)(upper + 0.999);
            if (lp_rs_cbr_sample(sequence, value, now)) busy = value;
        }
    }
#endif
    report(interval > UINT32_MAX ? UINT32_MAX : (uint32_t)interval, before, after, counts, busy);
}

esp_err_t lp_cca_start(void) {
    const esp_timer_create_args_t args = {
        .callback = sample, .name = "lp-cca", .skip_unhandled_events = true
    };
    esp_err_t err = esp_efuse_mac_get_default(device);
    if (err != ESP_OK) return err;
    err = esp_timer_create(&args, &probe);
    if (err != ESP_OK) return err;
    uint32_t scratch[2];
    phy_set_cca_cnt(CONFIG_LP_CCA_WINDOW, 1);
    started = esp_timer_get_time();
    armed = phy_get_cca_cnt(scratch);
    return esp_timer_start_periodic(probe, 100000);
}
