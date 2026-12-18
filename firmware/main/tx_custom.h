#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_wifi.h"

typedef struct {
    wifi_phy_rate_t rate;
    wifi_phy_mode_t phymode;
    bool ersu;
    bool dcm;
} lp_wifi_tx_rate_config_t;

/* esp_wifi_80211_tx() documents 24..1500 bytes. The internal path below has
 * no check of its own: a 1695-byte MPDU faults in the Wi-Fi ROM on ESP32-C5. */
#define LP_WIFI_TX_MIN_BYTES 24
#define LP_WIFI_TX_MAX_BYTES 1500

/*
 * ESP-IDF does not expose an 802.11p raw-transmit API for ESP32-C5. This
 * adapter uses the same internal ebuf/HMAC path as the tx-enabled upstream
 * firmware. It is therefore tied to the ESP-IDF revision in this project.
 */
esp_err_t lp_wifi_80211_tx(
    wifi_interface_t ifx,
    const void *buffer,
    int len,
    bool en_sys_seq,
    const lp_wifi_tx_rate_config_t *tx_rate_config,
    wifi_band_t band,
    wifi_bandwidth_t bandwidth,
    int64_t expires_us
);
