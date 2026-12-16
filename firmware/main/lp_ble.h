#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef bool (*lp_ble_rx_callback_t)(const uint8_t *data, size_t len);

typedef struct {
    uint32_t bytes_total;
    uint32_t notifications_total;
    uint32_t notify_failures_total;
    uint32_t capture_packets_total;
    uint32_t flags;
    uint32_t queue_depth;
    uint32_t queue_capacity;
    uint32_t mtu;
    uint32_t conn_interval;
    uint32_t conn_latency;
    uint32_t supervision_timeout;
    uint32_t tx_phy;
    uint32_t rx_phy;
} lp_ble_stats_t;

enum {
    LP_BLE_STATS_CONNECTED = 1u << 0,
    LP_BLE_STATS_NOTIFY_ENABLED = 1u << 1,
    LP_BLE_STATS_SECURED = 1u << 2,
};

esp_err_t lp_ble_init(lp_ble_rx_callback_t callback);
bool lp_ble_host_ready(void);
bool lp_ble_write(const uint8_t *data, size_t len, bool control);
uint32_t lp_ble_epoch(void);
bool lp_ble_credential_ready(uint32_t epoch);
bool lp_ble_session_ready(uint32_t epoch);
bool lp_ble_write_reply(const uint8_t *data, size_t len, uint32_t epoch);
void lp_ble_get_stats(lp_ble_stats_t *out);

/* USB is the trust anchor. Calling this permits exactly one new BLE connection
 * to perform SMP pairing and bonding. The previous owner is removed only when
 * a replacement peer completes secure pairing.
 * The window is consumed as soon as the first unknown peer connects, whether
 * pairing succeeds or fails. */
void lp_ble_begin_enrollment(void);
void lp_ble_compare(uint32_t token, bool accept);
void lp_ble_local_enrollment(bool open);
bool lp_ble_short_id(char out[8]);
