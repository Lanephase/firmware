#include "lp_ble_internal.h"
#include "lp_outq.h"
#include "platform.h"
#include "sdkconfig.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "os/os_mbuf.h"

#define LP_BLE_TX_QUEUE_DEPTH CONFIG_LP_BLE_OUTPUT_SLOTS
#define LP_BLE_NOTIFY_MAX 512u

typedef struct {
    uint16_t conn_handle;
    uint32_t epoch;
    uint16_t len;
    bool control;
    /* One empty-record delimiter, then an encoded frame. */
    uint8_t data[1 + LP_ENCODED_MAX];
} ble_tx_slot_t;

static lp_outq_t tx_queue;
static TaskHandle_t tx_task_handle;
static EXT_RAM_BSS_ATTR ble_tx_slot_t tx_slots[LP_BLE_TX_QUEUE_DEPTH];
static _Atomic uint32_t tx_bytes_total;
static _Atomic uint32_t tx_notifications_total;
static _Atomic uint32_t tx_notify_failures_total;
static _Atomic uint32_t tx_capture_packets_total;

void lp_ble_tx_wake(void)
{
    if (tx_task_handle != NULL) xTaskNotifyGive(tx_task_handle);
}

static bool take_next_tx_slot(uint8_t *slot_index) { return lp_outq_take(&tx_queue, slot_index); }

static void release_tx_slot(uint8_t slot_index) { lp_outq_release(&tx_queue, slot_index); }

/* The session that queued the record is still the live one. */
static bool session_matches(uint16_t handle, uint32_t epoch)
{
    return lp_ble_conn_handle() == handle && lp_ble_session_ready(epoch);
}

static void tx_task(void *param)
{
    (void)param;
    uint8_t slot_index = 0;
    size_t slot_offset = 0;
    bool have_slot = false;
    uint8_t notify[LP_BLE_NOTIFY_MAX];

    for (;;) {
        if (!have_slot) {
            if (!take_next_tx_slot(&slot_index)) {
                (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            }
            slot_offset = 0;
            have_slot = true;
        }

        ble_tx_slot_t *slot = &tx_slots[slot_index];
        if (!session_matches(slot->conn_handle, slot->epoch)) {
            release_tx_slot(slot_index);
            have_slot = false;
            continue;
        }

        const uint16_t mtu = ble_att_mtu(slot->conn_handle);
        size_t chunk_max = mtu > 3 ? (size_t)(mtu - 3) : 20u;
        if (chunk_max > sizeof(notify)) chunk_max = sizeof(notify);

        size_t notify_len = 0;
        uint32_t completed_capture_records = 0;
        uint16_t notify_handle = slot->conn_handle;
        uint32_t notify_epoch = slot->epoch;

        /* CTG1 is a byte stream, so one ATT notification may contain several
         * complete frames (and may split a large frame). Filling the MTU this
         * way substantially reduces GATT and host callback overhead for the
         * common case of small CAM/SPATEM packets. */
        while (notify_len < chunk_max && have_slot) {
            slot = &tx_slots[slot_index];
            // Keep a newly dequeued session's first record for the next batch.
            if (slot->conn_handle != notify_handle || slot->epoch != notify_epoch) break;
            if (!session_matches(slot->conn_handle, slot->epoch)) {
                release_tx_slot(slot_index);
                have_slot = false;
                break;
            }

            const size_t remaining = slot->len - slot_offset;
            const size_t available = chunk_max - notify_len;
            const size_t copy_len = remaining < available ? remaining : available;
            memcpy(notify + notify_len, slot->data + slot_offset, copy_len);
            notify_len += copy_len;
            slot_offset += copy_len;

            if (slot_offset == slot->len) {
                if (!slot->control) completed_capture_records++;
                release_tx_slot(slot_index);
                have_slot = false;
                slot_offset = 0;
                if (notify_len < chunk_max && take_next_tx_slot(&slot_index)) {
                    have_slot = true;
                }
            }
        }

        if (notify_len == 0) continue;

        bool sent = false;
        const int64_t retry_started = esp_timer_get_time();
        for (;;) {
            if (!session_matches(notify_handle, notify_epoch)) break;

            struct os_mbuf *om = ble_hs_mbuf_from_flat(notify, notify_len);
            const int rc = om == NULL ? BLE_HS_ENOMEM :
                ble_gatts_notify_custom(notify_handle, lp_ble_tx_value_handle(), om);
            if (rc == 0) {
                atomic_fetch_add(&tx_notifications_total, 1);
                atomic_fetch_add(&tx_bytes_total, (uint32_t)notify_len);
                if (completed_capture_records != 0) {
                    atomic_fetch_add(&tx_capture_packets_total, completed_capture_records);
                }
                sent = true;
                break;
            }
            if (rc != BLE_HS_ENOMEM) {
                (void)ble_gap_terminate(notify_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }

            /* A completion notification normally wakes us immediately when
             * NimBLE frees mbufs. New output also wakes this task, so retrying
             * is event-driven rather than polling. */
            if (esp_timer_get_time() - retry_started >= 1000000) {
                (void)ble_gap_terminate(notify_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        }

        if (!sent) atomic_fetch_add(&tx_notify_failures_total, 1);

        /* If a failed notification contained the first bytes of a large frame,
         * discard that remainder. Continuing it would create a syntactically
         * valid but corrupt stream if the link stays up long enough to dequeue
         * more data before termination completes. */
        if (!sent && have_slot && slot_offset != 0) {
            release_tx_slot(slot_index);
            have_slot = false;
            slot_offset = 0;
        }
    }
}

bool lp_ble_tx_init(void) { return lp_outq_init(&tx_queue, LP_BLE_TX_QUEUE_DEPTH); }

bool lp_ble_tx_start(void)
{
    return xTaskCreate(tx_task, "lp_ble_tx", 4096, NULL, 3, &tx_task_handle) == pdPASS;
}

static bool write_for_epoch(const uint8_t *data, size_t len, bool control, uint32_t epoch)
{
    const uint16_t handle = lp_ble_conn_handle();
    if (data == NULL || len == 0 || len > LP_ENCODED_MAX ||
        handle == LP_BLE_INVALID_CONN_HANDLE || !lp_ble_session_ready(epoch)) return false;

    uint8_t slot_index;
    if (!lp_outq_acquire(&tx_queue, control, &slot_index)) return false;

    ble_tx_slot_t *slot = &tx_slots[slot_index];
    slot->conn_handle = handle;
    slot->epoch = epoch;
    slot->control = control;
    // An empty record before every frame also repairs a subscribe-off/on
    // transition that abandoned a partly emitted record on this connection.
    slot->len = (uint16_t)(len + 1);
    slot->data[0] = 0;
    memcpy(slot->data + 1, data, len);
    if (!lp_outq_commit(&tx_queue, slot_index, control)) return false;
    lp_ble_tx_wake();
    return true;
}

bool lp_ble_write(const uint8_t *data, size_t len, bool control)
{
    const uint32_t epoch = lp_ble_epoch();
    if (!lp_ble_session_ready(epoch)) return true;
    return write_for_epoch(data, len, control, epoch);
}

bool lp_ble_write_reply(const uint8_t *data, size_t len, uint32_t epoch)
{
    return write_for_epoch(data, len, true, epoch);
}

void lp_ble_tx_stats(lp_ble_stats_t *out)
{
    out->bytes_total = atomic_load(&tx_bytes_total);
    out->notifications_total = atomic_load(&tx_notifications_total);
    out->notify_failures_total = atomic_load(&tx_notify_failures_total);
    out->capture_packets_total = atomic_load(&tx_capture_packets_total);
    out->queue_capacity = LP_BLE_TX_QUEUE_DEPTH;
    out->queue_depth = lp_outq_depth(&tx_queue);
}
