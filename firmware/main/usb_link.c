/* USB Serial/JTAG transport. A reader task hands raw input to Rust; a writer
 * task drains the output slot queue, control records first. */
#include "sdkconfig.h"
#include "usb_link.h"
#include "lp_outq.h"
#include "platform.h"
#if CONFIG_LP_CCA_PROBE
#include "lp_cca.h"
#endif
#include <stdatomic.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define TAG "lp-usb"
/* The IDF ISR drains the USB FIFO into this ring buffer and drops a packet that
 * does not fit, without NAKing the host. Hold two complete records, so that a
 * maximum-size request survives while the reader waits for an input chunk. */
#define USB_RX_BUFFER (2 * LP_ENCODED_MAX)
#define USB_SLOTS 4

static TaskHandle_t usb_reader_task, usb_writer_task;
static lp_outq_t usb_queue;
static _Atomic uint32_t usb_partial_drops;
static _Atomic uint32_t usb_bytes_total;
static _Atomic uint32_t usb_capture_packets_total;
typedef struct { size_t len; bool control; uint8_t bytes[LP_ENCODED_MAX]; } usb_slot_t;
static EXT_RAM_BSS_ATTR usb_slot_t usb_slots[USB_SLOTS];

void lp_platform_input_consumed(void) { xTaskNotifyGive(usb_reader_task); }

static void usb_read_task(void *arg) {
    (void)arg;
    uint8_t bytes[256];
    for (;;) {
        /* The IDF driver's USB interrupt wakes this blocked task. No polling. */
        int n = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), portMAX_DELAY);
        if (n <= 0) continue;
        while (!lp_rs_input(bytes, (size_t)n, true, 0))
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}
static bool write_all(const uint8_t *bytes, size_t len) {
    /* One deadline for the whole record, not one timeout per partial write. */
    const int64_t end = esp_timer_get_time() + CONFIG_LP_SERIAL_WRITE_TIMEOUT_MS * 1000LL;
    while (len) {
        int64_t remaining = end - esp_timer_get_time();
        if (remaining <= 0 || !usb_serial_jtag_is_connected()) return false;
        TickType_t ticks = pdMS_TO_TICKS((remaining + 999) / 1000);
        if (!ticks) ticks = 1;
        int n = usb_serial_jtag_write_bytes(bytes, len, ticks);
        if (n <= 0) return false;
        bytes += n; len -= (size_t)n;
    }
    return true;
}
#if CONFIG_LP_CCA_PROBE
/* A separate single-record mailbox keeps the timer out of the capture pool.
 * A slow host observes sequence gaps instead of delayed measurements. */
static QueueHandle_t usb_cca;
void lp_usb_cca_report(const uint8_t record[LP_CCA_RECORD_SIZE]) {
    if (!usb_serial_jtag_is_connected()) return;
    (void)xQueueOverwrite(usb_cca, record);
    xTaskNotifyGive(usb_writer_task);
}
#endif

static void usb_write_task(void *arg) {
    (void)arg;
    bool needs_delimiter = true;
    for (;;) {
        uint8_t slot = USB_SLOTS;
        const uint8_t *bytes;
        size_t len;
        bool capture = false;
        if (!lp_outq_take_control(&usb_queue, &slot)) slot = USB_SLOTS;
#if CONFIG_LP_CCA_PROBE
        uint8_t diagnostic[LP_CCA_RECORD_SIZE];
        if (slot == USB_SLOTS && xQueueReceive(usb_cca, diagnostic, 0) == pdTRUE) {
            bytes = diagnostic;
            len = sizeof(diagnostic);
        } else
#endif
        {
            if (slot == USB_SLOTS && !lp_outq_take_capture(&usb_queue, &slot)) {
                (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            }
            bytes = usb_slots[slot].bytes;
            len = usb_slots[slot].len;
            capture = !usb_slots[slot].control;
        }
        if (usb_serial_jtag_is_connected()) {
            const uint8_t zero = 0;
            bool ready = !needs_delimiter || write_all(&zero, 1);
            bool ok = ready && write_all(bytes, len);
            needs_delimiter = !ok;
            if (ok) {
                atomic_fetch_add(&usb_bytes_total, (uint32_t)len);
                if (capture) atomic_fetch_add(&usb_capture_packets_total, 1);
            } else atomic_fetch_add(&usb_partial_drops, 1);
        } else needs_delimiter = true;
        if (slot != USB_SLOTS) lp_outq_release(&usb_queue, slot);
    }
}

bool lp_usb_emit(const uint8_t *data, size_t len, bool control)
{
    if (!usb_serial_jtag_is_connected()) return true;
    uint8_t slot;
    if (len > LP_ENCODED_MAX || !lp_outq_acquire(&usb_queue, control, &slot)) return false;
    usb_slots[slot].len = len;
    usb_slots[slot].control = control;
    memcpy(usb_slots[slot].bytes, data, len);
    if (!lp_outq_commit(&usb_queue, slot, control)) return false;
    xTaskNotifyGive(usb_writer_task);
    return true;
}

bool lp_usb_connected(void) { return usb_serial_jtag_is_connected(); }

void lp_usb_stats(lp_platform_stats_t *out)
{
    out->usb_bytes_total = atomic_load(&usb_bytes_total);
    out->usb_partial_drops_total = atomic_load(&usb_partial_drops);
    out->usb_capture_packets_total = atomic_load(&usb_capture_packets_total);
    out->usb_queue_capacity = USB_SLOTS;
    out->usb_queue_depth = lp_outq_depth(&usb_queue);
    if (usb_serial_jtag_is_connected()) out->flags |= 1u << 0;
}

esp_err_t lp_usb_install(void)
{
    usb_serial_jtag_driver_config_t usb = { .rx_buffer_size = USB_RX_BUFFER, .tx_buffer_size = LP_ENCODED_MAX };
    return usb_serial_jtag_driver_install(&usb);
}

esp_err_t lp_usb_start(void)
{
#if CONFIG_LP_CCA_PROBE
    usb_cca = xQueueCreate(1, LP_CCA_RECORD_SIZE);
    if (!usb_cca) return ESP_ERR_NO_MEM;
#endif
    if (!lp_outq_init(&usb_queue, USB_SLOTS)) return ESP_ERR_NO_MEM;
    if (xTaskCreate(usb_read_task, "usb-rx", 3072, NULL, 4, &usb_reader_task) != pdPASS ||
        xTaskCreate(usb_write_task, "usb-tx", 3072, NULL, 3, &usb_writer_task) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}
