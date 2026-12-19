#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Largest decoded CTG1 output record (capture header, packet, CRC) and its
 * COBS encoding with the trailing delimiter. Both transports size slots so.
 * Expand only where sdkconfig.h is included. */
#define LP_DECODED_MAX (32 + CONFIG_LP_MAX_PACKET_BYTES + 4)
#define LP_ENCODED_MAX (LP_DECODED_MAX + LP_DECODED_MAX / 254 + 2)

/* Free output slots that USB and BLE keep for control records. */
#define LP_OUTPUT_CONTROL_RESERVE 2u

typedef struct {
    uint32_t uptime_ms;
    uint32_t usb_bytes_total;
    uint32_t ble_bytes_total;
    uint32_t ble_notifications_total;
    uint32_t usb_partial_drops_total;
    uint32_t ble_notify_failures_total;
    uint32_t usb_capture_packets_total;
    uint32_t ble_capture_packets_total;
    uint32_t flags;
    uint32_t usb_queue_depth;
    uint32_t usb_queue_capacity;
    uint32_t ble_queue_depth;
    uint32_t ble_queue_capacity;
    uint32_t ble_mtu;
    uint32_t ble_conn_interval;
    uint32_t ble_conn_latency;
    uint32_t ble_supervision_timeout;
    uint32_t ble_tx_phy;
    uint32_t ble_rx_phy;
} lp_platform_stats_t;
// Mirrored by `PlatformStats` in src/runtime/ffi.rs, which asserts the same size.
_Static_assert(sizeof(lp_platform_stats_t) == 19 * sizeof(uint32_t), "lp_platform_stats_t layout");

void lp_rs_run(void) __attribute__((noreturn));
void lp_rs_capture(const uint8_t *, size_t, uint64_t, int8_t, uint8_t, uint8_t);
bool lp_rs_input(const uint8_t *, size_t, bool, uint32_t);
void lp_rs_ble_gap(void);
void lp_rs_ble_reset(void);
void lp_rs_tx_done(int32_t, uint16_t);
void lp_rs_dcc_radio_queue(uint32_t depth, uint32_t capacity);
void lp_rs_dcc_radio_enqueued(void);
void lp_rs_dcc_tx_result(int32_t status);
void lp_rs_statistics_tick(void);
void lp_platform_stats(lp_platform_stats_t *out);
uint32_t lp_platform_slot(void);
bool lp_platform_display(void);
