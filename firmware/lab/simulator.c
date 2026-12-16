/* Dedicated shielded-fixture image. No host frame input, BLE, OTA or ITS payloads. */
#include "tx_custom.h"
#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "hal/modem_syscon_ll.h"
#include "nvs_flash.h"
#include <string.h>

#if !CONFIG_IDF_TARGET_ESP32C5 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(6, 1, 1)
#error "Unqualified radio ABI"
#endif

void phy_change_channel(int channel, int arg1, int arg2, int ht_mode);
void phy_11p_set(int enable, int arg);
extern const uint8_t dataset[] asm("_binary_hannover_bin_start");
extern const uint8_t dataset_end[] asm("_binary_hannover_bin_end");

static void status(const char *text) {
    usb_serial_jtag_write_bytes(text, strlen(text), pdMS_TO_TICKS(40));
}

static void radio_start(void) {
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(nvs_flash_init());
    modem_syscon_ll_enable_fe_40m_clock(&MODEM_SYSCON, 1);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    phy_11p_set(1, 0);
    ESP_ERROR_CHECK(esp_wifi_set_channel(140, WIFI_SECOND_CHAN_NONE));
    phy_change_channel(CONFIG_LP_RX_FREQUENCY_MHZ, 1, 0, 0);
}

void app_main(void) {
    usb_serial_jtag_driver_config_t usb = {.rx_buffer_size = 128, .tx_buffer_size = 256};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
    if (dataset_end - dataset != 900 * 512) {
        status("LAB BAD DATA\n");
        return;
    }
    // Local experimental EtherType. This never enters a GeoNetworking decoder.
    uint8_t frame[32 + 512] = {
        8,0,0,0, 255,255,255,255,255,255, 0,0,0,0,0,0,
        255,255,255,255,255,255, 0,0, 0xaa,0xaa,3,0,0,0,0x88,0xb5
    };
    const lp_wifi_tx_rate_config_t rate = {.rate = WIFI_PHY_RATE_12M, .phymode = WIFI_PHY_MODE_11A};
    radio_start();
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, frame + 10));
    int64_t lease = 0, due = 0;
    unsigned tick = 0;
    char line[32];
    size_t used = 0;
    for (;;) {
        char c;
        int n = usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(25));
        int64_t now = esp_timer_get_time();
        if (!usb_serial_jtag_is_connected() || (lease && now >= lease)) {
            if (lease) status("LAB STOP\n");
            lease = 0;
            used = 0;
            if (!usb_serial_jtag_is_connected()) {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
        }
        if (n == 1) {
            if (c == '\n') {
                line[used] = 0;
                if (!lease && !strcmp(line, "START SHIELDED LAB")) {
                    tick = 0;
                    due = now;
                    lease = now + 2500000;
                    status("LAB START\n");
                } else if (lease && !strcmp(line, "KEEP")) {
                    lease = now + 2500000;
                } else {
                    lease = 0;
                    status("LAB STOP\n");
                }
                used = 0;
            } else if (used < sizeof(line) - 1 && c >= ' ' && c <= '~') {
                line[used++] = c;
            } else {
                lease = 0;
                used = 0;
            }
        }
        if (!lease || now < due) continue;
        const uint8_t *record = dataset + tick * 512;
        if (memcmp(record, "LP-TEST1", 8) || (record[40] * 256u + record[41]) != tick) {
            status("LAB BAD DATA\n");
            return;
        }
        memcpy(frame + 32, record, 512);
        if (lp_wifi_80211_tx(WIFI_IF_STA, frame, sizeof(frame), true, &rate,
                            WIFI_BAND_5G, WIFI_BW20, now + 100000) != ESP_OK) {
            lease = 0;
            status("LAB ERROR\n");
            continue;
        }
        tick = (tick + 1) % 900;
        due += 1000000;
        if (due <= now) due = now + 1000000;
        status("LAB SUBMITTED\n");
    }
}
