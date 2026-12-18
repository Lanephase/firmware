/* ESP-IDF ABI boundary. Rust owns framing, input parsing and packet lifetime.
 * This file owns driver/RTOS objects and translates C bitfield metadata. */
#include "sdkconfig.h"
#include "platform.h"
#if CONFIG_LP_CCA_PROBE
#include "lp_cca.h"
#endif
#include "ctg1.h"
#include "ble_ingress.h"
#include "lp_ble.h"
#include "tx_custom.h"
#include "ui/ui.h"
#include "settings.h"
#include <string.h>
#include <stdatomic.h>
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_ota_ops.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_idf_version.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/modem_syscon_ll.h"
#include "nvs_flash.h"

#if !CONFIG_IDF_TARGET_ESP32C5
#error "This radio adapter requires ESP32-C5"
#endif
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(6, 1, 1)
#error "Use ESP-IDF 6.1.1; the private radio ABI must be verified before an SDK upgrade"
#endif

#ifndef CONFIG_LP_LED_ACTIVE_LOW
#define CONFIG_LP_LED_ACTIVE_LOW 0
#endif
#ifndef CONFIG_LP_ANTENNA_EXTERNAL
#define CONFIG_LP_ANTENNA_EXTERNAL 0
#endif

#define TAG "lp-rs"
#define DECODED_MAX (32 + CONFIG_LP_MAX_PACKET_BYTES + 4)
#define ENCODED_MAX (DECODED_MAX + DECODED_MAX / 254 + 2)
/* The IDF ISR drains the USB FIFO into this ring buffer and drops a packet that
 * does not fit, without NAKing the host. Hold two complete records, so that a
 * maximum-size request survives while the reader waits for an input chunk. */
#define USB_RX_BUFFER (2 * ENCODED_MAX)
#define USB_SLOTS 4
#define CONTROL_RESERVE 2
#define RADIO_QUEUE_CAPACITY 1
#define LP_EMIT_USB_DROPPED 0x01u
#define LP_EMIT_BLE_DROPPED 0x02u
static TaskHandle_t executor_task, usb_reader_task, usb_writer_task;
static QueueHandle_t usb_free, usb_capture, usb_control;
#if !CONFIG_LP_RX_ONLY
static QueueHandle_t radio_queue;
#endif
static esp_timer_handle_t stats_timer;
#if CONFIG_LP_LED_ENABLED
static esp_timer_handle_t led_timer;
static _Atomic bool led_active;
#endif
static bool ble_discard;
static _Atomic uint32_t usb_partial_drops;
static _Atomic uint32_t usb_bytes_total;
static _Atomic uint32_t usb_capture_packets_total;
typedef struct { size_t len; bool control; uint8_t bytes[ENCODED_MAX]; } usb_slot_t;
static EXT_RAM_BSS_ATTR usb_slot_t usb_slots[USB_SLOTS];
#if !CONFIG_LP_RX_ONLY
typedef struct {
    const uint8_t *bytes;
    size_t len;
    bool seq;
    bool report;
    bool usb;
    uint32_t epoch;
    int64_t expires_us;
} radio_job_t;
#endif

void phy_change_channel(int channel, int arg1, int arg2, int ht_mode);
void phy_11p_set(int enable, int arg);

/* C5 is single-core. Save/restore the interrupt level, including nested calls.
 * These are the same primitives used by the IDF RISC-V critical sections. */
uint32_t lp_platform_enter(void) { return portSET_INTERRUPT_MASK_FROM_ISR(); }
void lp_platform_exit(uint32_t state) { portCLEAR_INTERRUPT_MASK_FROM_ISR(state); }
void lp_platform_wake(void) { if (executor_task) xTaskNotifyGive(executor_task); }
void lp_platform_wait(void) { (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY); }
void lp_platform_input_consumed(void) { xTaskNotifyGive(usb_reader_task); }

#if CONFIG_LP_LED_ENABLED
static void led_off(void *arg) {
    (void)arg;
    gpio_set_level(CONFIG_LP_LED_GPIO, CONFIG_LP_LED_ACTIVE_LOW ? 1 : 0);
    atomic_store_explicit(&led_active, false, memory_order_release);
}
void lp_platform_led(void) {
    /* At high packet rates, restarting an esp_timer for every frame adds
     * avoidable timer-queue traffic. One pulse already indicates activity;
     * ignore additional packets until that pulse expires. */
    if (atomic_exchange_explicit(&led_active, true, memory_order_acq_rel)) return;
    gpio_set_level(CONFIG_LP_LED_GPIO, CONFIG_LP_LED_ACTIVE_LOW ? 0 : 1);
    int64_t timeout = CONFIG_LP_LED_PULSE_MS * 1000LL;
    if (esp_timer_start_once(led_timer, timeout) != ESP_OK) {
        atomic_store_explicit(&led_active, false, memory_order_release);
    }
}
#else
void lp_platform_led(void) {}
#endif

static void statistics_tick(void *arg) {
    (void)arg;
    lp_rs_statistics_tick();
}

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
        (void)xQueueReceive(usb_control, &slot, 0);
#if CONFIG_LP_CCA_PROBE
        uint8_t diagnostic[LP_CCA_RECORD_SIZE];
        if (slot == USB_SLOTS && xQueueReceive(usb_cca, diagnostic, 0) == pdTRUE) {
            bytes = diagnostic;
            len = sizeof(diagnostic);
        } else
#endif
        {
            if (slot == USB_SLOTS && xQueueReceive(usb_capture, &slot, 0) != pdTRUE) {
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
        if (slot != USB_SLOTS) (void)xQueueSend(usb_free, &slot, 0);
    }
}

uint32_t lp_platform_emit(const uint8_t *data, size_t len, bool control, bool usb_only) {
    uint32_t dropped = 0;
    if (len > ENCODED_MAX) return LP_EMIT_USB_DROPPED | (usb_only ? 0u : LP_EMIT_BLE_DROPPED);
    if (usb_serial_jtag_is_connected()) {
        uint8_t slot;
        /* Capture cannot consume the last two control-response buffers. Only
         * the single Embassy executor produces, so this capacity check is safe. */
        if ((!control && uxQueueMessagesWaiting(usb_free) <= CONTROL_RESERVE) ||
            xQueueReceive(usb_free, &slot, 0) != pdTRUE) dropped |= LP_EMIT_USB_DROPPED;
        else {
            usb_slots[slot].len = len;
            usb_slots[slot].control = control;
            memcpy(usb_slots[slot].bytes, data, len);
            if (xQueueSend(control ? usb_control : usb_capture, &slot, 0) != pdTRUE) {
                (void)xQueueSend(usb_free, &slot, 0);
                dropped |= LP_EMIT_USB_DROPPED;
            } else {
                xTaskNotifyGive(usb_writer_task);
            }
        }
    }
    if (!usb_only && !lp_ble_write(data, len, control)) dropped |= LP_EMIT_BLE_DROPPED;
    return dropped;
}

void lp_platform_stats(lp_platform_stats_t *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    /* EN 302 663 4.3.2 and TS 102 687 5 require channel measurements.
     * Capture throughput excludes undecodable traffic and energy-only busy
     * periods. The separate DCC measurement path never derives channel
     * occupancy or transmission admission from these statistics. */
    out->uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
    out->usb_bytes_total = atomic_load(&usb_bytes_total);
    out->usb_partial_drops_total = atomic_load(&usb_partial_drops);
    out->usb_capture_packets_total = atomic_load(&usb_capture_packets_total);
    out->usb_queue_capacity = USB_SLOTS;
    if (usb_free != NULL) {
        const UBaseType_t free_slots = uxQueueMessagesWaiting(usb_free);
        out->usb_queue_depth = free_slots <= USB_SLOTS ? USB_SLOTS - (uint32_t)free_slots : 0;
    }
    if (usb_serial_jtag_is_connected()) out->flags |= 1u << 0;

    lp_ble_stats_t ble = {0};
    lp_ble_get_stats(&ble);
    out->ble_bytes_total = ble.bytes_total;
    out->ble_notifications_total = ble.notifications_total;
    out->ble_notify_failures_total = ble.notify_failures_total;
    out->ble_capture_packets_total = ble.capture_packets_total;
    out->ble_queue_depth = ble.queue_depth;
    out->ble_queue_capacity = ble.queue_capacity;
    out->ble_mtu = ble.mtu;
    out->ble_conn_interval = ble.conn_interval;
    out->ble_conn_latency = ble.conn_latency;
    out->ble_supervision_timeout = ble.supervision_timeout;
    out->ble_tx_phy = ble.tx_phy;
    out->ble_rx_phy = ble.rx_phy;
    if (ble.flags & LP_BLE_STATS_CONNECTED) out->flags |= 1u << 1;
    if (ble.flags & LP_BLE_STATS_NOTIFY_ENABLED) out->flags |= 1u << 2;
    if (ble.flags & LP_BLE_STATS_SECURED) out->flags |= 1u << 3;
}

#ifdef LP_LAB_DCC
#include "lp_tx_observation.h"
static portMUX_TYPE report_lock = portMUX_INITIALIZER_UNLOCKED;
static bool report_registered;
static lp_tx_observation_t observation;

static void observe_tx(const esp_80211_tx_info_t *info) {
    if (!info || info->ifidx != WIFI_IF_STA) return;
    uint8_t code = info->tx_status == WIFI_SEND_SUCCESS ? 2 :
                   info->tx_status == WIFI_SEND_FAIL ? 3 : 1;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&report_lock);
    lp_tx_observe(&observation, info->data, info->des_addr, info->src_addr, now, code);
    portEXIT_CRITICAL(&report_lock);
}

static void arm_observation(const uint8_t *frame) {
    portENTER_CRITICAL(&report_lock);
    lp_tx_arm(&observation, frame, esp_timer_get_time(), report_registered);
    portEXIT_CRITICAL(&report_lock);
}

static uint16_t finish_observation(esp_err_t status) {
    // Wait outside the Wi-Fi lock. A timeout is an unknown observation.
    for (;;) {
        portENTER_CRITICAL(&report_lock);
        uint16_t result = lp_tx_poll(&observation, esp_timer_get_time(), status == ESP_OK);
        portEXIT_CRITICAL(&report_lock);
        if (result || status != ESP_OK) return result;
        vTaskDelay(1);
    }
}
#endif

#if !CONFIG_LP_RX_ONLY
/* TS 103 900 6.1.3 and TS 103 300-3 6.2/6.4 require the host service
 * to schedule generation and containers. These opaque records contain no
 * authoritative mobility state. Do not retry, replay or refresh timestamps.
 * A driver result acknowledges submission only, never on-air delivery. */
static void radio_worker(void *arg) {
    (void)arg;
    const lp_wifi_tx_rate_config_t rate = {
        .rate = WIFI_PHY_RATE_12M, .phymode = WIFI_PHY_MODE_11A,
        .ersu = false, .dcm = false,
    };
    radio_job_t job;
    for (;;) {
        if (xQueueReceive(radio_queue, &job, portMAX_DELAY) == pdTRUE) {
#ifdef LP_LAB_DCC
            lp_rs_dcc_radio_queue((uint32_t)uxQueueMessagesWaiting(radio_queue), RADIO_QUEUE_CAPACITY);
#endif
            if (esp_timer_get_time() >= job.expires_us) {
#ifdef LP_LAB_DCC
                lp_rs_dcc_tx_result(ESP_ERR_TIMEOUT);
#endif
                lp_rs_tx_done(ESP_ERR_TIMEOUT, 0);
                continue;
            }
            // A queued request must still have a live return path at dispatch.
            if (job.usb ? !usb_serial_jtag_is_connected() : !lp_ble_session_ready(job.epoch)) {
                lp_rs_tx_done(ESP_ERR_INVALID_STATE, 0);
                continue;
            }
            uint16_t report = 0;
#ifdef LP_LAB_DCC
            if (job.report) arm_observation(job.bytes);
#endif
            esp_err_t status = lp_wifi_80211_tx(WIFI_IF_STA, job.bytes,
                (int)job.len, job.seq, &rate, WIFI_BAND_5G, WIFI_BW20, job.expires_us);
#ifdef LP_LAB_DCC
            lp_rs_dcc_tx_result(status);
            if (job.report) report = finish_observation(status);
#endif
            lp_rs_tx_done(status, report);
        }
    }
}
#endif

void lp_platform_tx(const uint8_t *bytes, size_t len, bool system_sequence, bool report, bool usb,
                      uint32_t epoch, int64_t expires_us) {
#if CONFIG_LP_RX_ONLY
    (void)bytes; (void)len; (void)system_sequence; (void)report; (void)usb; (void)epoch; (void)expires_us;
    lp_rs_tx_done(ESP_ERR_NOT_SUPPORTED, 0);
#else
    const radio_job_t job = { bytes, len, system_sequence, report, usb, epoch, expires_us };
    if (xQueueSend(radio_queue, &job, 0) != pdTRUE) lp_rs_tx_done(ESP_ERR_NO_MEM, 0);
    else {
#ifdef LP_LAB_DCC
        /* Record the successful insertion even if the worker runs before this
         * task resumes, then publish the actual queue depth. */
        lp_rs_dcc_radio_enqueued();
        lp_rs_dcc_radio_queue((uint32_t)uxQueueMessagesWaiting(radio_queue), RADIO_QUEUE_CAPACITY);
#endif
    }
#endif
}

static bool ble_rx(const uint8_t *bytes, size_t len) {
    return lp_ble_ingest(&ble_discard, bytes, len, lp_ble_epoch());
}
void lp_platform_ble_disconnected(void) {
    ble_discard = false;
    lp_rs_ble_reset();
}
void lp_platform_enroll(void) { lp_ble_begin_enrollment(); }

extern int32_t lp_update_command(bool usb, uint32_t epoch, uint8_t operation,
                                   uint32_t value, const uint8_t *data, size_t length);
extern void lp_update_expire(void);

int32_t lp_platform_update(bool usb, uint32_t epoch, uint8_t operation, uint32_t value,
                             const uint8_t *data, size_t length)
{
    return lp_update_command(usb, epoch, operation, value, data, length);
}

bool lp_platform_ble_reply(const uint8_t *data, size_t len, uint32_t epoch)
{
    return lp_ble_write_reply(data, len, epoch);
}

void lp_platform_update_expire(void) { lp_update_expire(); }

void lp_platform_ui_packets(uint32_t pps) { lp_settings_rate(pps); lp_ui_packets(pps); }

/* Shortest 802.11 header the capture path accepts, and the bytes the
 * ESP32-C5 receive path appends after the MPDU (see sniffer()). */
#define LP_RX_MIN_MPDU 24
#define LP_RX_C5_TRAILER 8

static void sniffer(void *buf, wifi_promiscuous_pkt_type_t type) {
    const wifi_promiscuous_pkt_t *packet = buf;
    if (!packet || type == WIFI_PKT_MISC || packet->rx_ctrl.rx_state != 0) return;
#if CONFIG_IDF_TARGET_ESP32C5
    /* On the ESP32-C5, dump_len and sig_len both equal the MPDU plus 8 bytes:
     * zero padding to a 4-byte boundary and a receive status word, measured
     * over the air on two boards with the custom and the official TX path.
     * Deliver the MPDU only. */
    if (packet->rx_ctrl.dump_len < LP_RX_MIN_MPDU + LP_RX_C5_TRAILER) return;
    size_t len = packet->rx_ctrl.dump_len - LP_RX_C5_TRAILER;
#elif CONFIG_SOC_WIFI_HE_SUPPORT
    size_t len = packet->rx_ctrl.dump_len;
#else
    if (packet->rx_ctrl.sig_len < 4) return;
    size_t len = packet->rx_ctrl.sig_len - 4;
#endif
    lp_rs_capture(packet->payload, len, packet->rx_ctrl.timestamp,
                    packet->rx_ctrl.rssi, (uint8_t)type, packet->rx_ctrl.rx_state);
}
static esp_err_t wifi_start(void) {
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    wifi_promiscuous_filter_t filter = { .filter_mask = WIFI_PROMIS_FILTER_MASK_ALL & ~WIFI_PROMIS_FILTER_MASK_FCSFAIL };
    modem_syscon_ll_enable_fe_40m_clock(&MODEM_SYSCON, 1);
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
#ifdef LP_LAB_DCC
    report_registered = esp_wifi_register_80211_tx_cb(observe_tx) == ESP_OK;
#endif
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_filter(&filter), TAG, "filter");
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_rx_cb(sniffer), TAG, "callback");
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous(true), TAG, "promiscuous");
    /* EN 302 663 4.2 and 5 require physical measurements. The private
     * driver controls do not certify bandwidth, spectral mask, sensitivity
     * or TX power. The configured frequency is a nominal center only. */
    phy_11p_set(1, 0);
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(140, WIFI_SECOND_CHAN_NONE), TAG, "channel");
    phy_change_channel(CONFIG_LP_RX_FREQUENCY_MHZ, 1, 0, 0);
    return ESP_OK;
}
static bool ota_pending_verification(void) {
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

static void reject_pending_ota(void) {
    if (!ota_pending_verification()) return;
    (void)esp_ota_mark_app_invalid_rollback_and_reboot();
    esp_restart();
}

static esp_err_t start_drivers(void) {
    usb_serial_jtag_driver_config_t usb = { .rx_buffer_size = USB_RX_BUFFER, .tx_buffer_size = ENCODED_MAX };
    ESP_RETURN_ON_ERROR(usb_serial_jtag_driver_install(&usb), TAG, "USB");
#if CONFIG_LP_LED_ENABLED
    const gpio_config_t led = { .pin_bit_mask = 1ULL << CONFIG_LP_LED_GPIO, .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_config(&led), TAG, "LED");
    led_off(NULL);
    const esp_timer_create_args_t timer = { .callback = led_off, .name = "lp-led" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer, &led_timer), TAG, "timer");
#endif
#if CONFIG_LP_ANTENNA_SWITCH
    const gpio_config_t antenna = { .pin_bit_mask = 1ULL << CONFIG_LP_ANTENNA_SWITCH_GPIO, .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_config(&antenna), TAG, "antenna");
    ESP_RETURN_ON_ERROR(gpio_set_level(CONFIG_LP_ANTENNA_SWITCH_GPIO, CONFIG_LP_ANTENNA_EXTERNAL ? 1 : 0), TAG, "antenna");
#endif
    const esp_timer_create_args_t stats = { .callback = statistics_tick, .name = "lp-stats" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&stats, &stats_timer), TAG, "stats timer");
#if CONFIG_LP_CCA_PROBE
    usb_cca = xQueueCreate(1, LP_CCA_RECORD_SIZE);
    if (!usb_cca) return ESP_ERR_NO_MEM;
#endif
    usb_free = xQueueCreate(USB_SLOTS, sizeof(uint8_t));
    usb_capture = xQueueCreate(USB_SLOTS, sizeof(uint8_t));
    usb_control = xQueueCreate(USB_SLOTS, sizeof(uint8_t));
    if (!usb_free || !usb_capture || !usb_control) return ESP_ERR_NO_MEM;
#if !CONFIG_LP_RX_ONLY
    radio_queue = xQueueCreate(RADIO_QUEUE_CAPACITY, sizeof(radio_job_t));
    if (!radio_queue) return ESP_ERR_NO_MEM;
#endif
    for (uint8_t i = 0; i < USB_SLOTS; ++i) (void)xQueueSend(usb_free, &i, 0);
    if (xTaskCreate(usb_read_task, "usb-rx", 3072, NULL, 4, &usb_reader_task) != pdPASS ||
        xTaskCreate(usb_write_task, "usb-tx", 3072, NULL, 3, &usb_writer_task) != pdPASS) return ESP_ERR_NO_MEM;
#if !CONFIG_LP_RX_ONLY
    if (xTaskCreate(radio_worker, "radio-tx", 4096, NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
#endif
    ESP_RETURN_ON_ERROR(lp_ble_init(ble_rx), TAG, "BLE");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(stats_timer, 1000000), TAG, "stats start");
    ESP_RETURN_ON_ERROR(wifi_start(), TAG, "Wi-Fi");
#if CONFIG_LP_CCA_PROBE
    ESP_RETURN_ON_ERROR(lp_cca_start(), TAG, "CCA probe");
#endif
    if (ota_pending_verification()) {
        const int64_t deadline = esp_timer_get_time() + 5000000;
        while (!lp_ble_host_ready() && esp_timer_get_time() < deadline) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!lp_ble_host_ready() || esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
            reject_pending_ota();
            return ESP_FAIL;
        }
        lp_ui_confirm_ota();
    }
    return ESP_OK;
}
int32_t lp_platform_start(void) {
    esp_err_t err = start_drivers();
    if (err != ESP_OK) {
        esp_rom_printf("Lanephase startup failed: 0x%x, internal heap: %u bytes free\n",
                       (unsigned)err, (unsigned)esp_get_free_internal_heap_size());
    }
    return err;
}

void app_main(void) {
    executor_task = xTaskGetCurrentTaskHandle();
    esp_log_level_set("*", ESP_LOG_NONE);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK && !lp_settings_init()) err = ESP_FAIL;
    lp_ui_start();
    if (err != ESP_OK) {
        lp_ui_pairing_changed((lp_ui_pairing_t){ .link = LP_LINK_ERROR });
        reject_pending_ota();
        esp_rom_printf("Lanephase recovery: NVS init failed (%d); storage preserved.\n", (int)err);
        return;
    }
    lp_ui_check_ota();
    lp_rs_run();
}

bool lp_platform_display(void) { return lp_ui_has_display(); }

/* Report the running partition table, not a guessed size from the board name.
 * A legacy table is readable but must never qualify for the new update path. */
uint32_t lp_platform_slot(void)
{
    const esp_partition_t *a = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
        ESP_PARTITION_SUBTYPE_APP_OTA_0, "ota_0");
    const esp_partition_t *b = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
        ESP_PARTITION_SUBTYPE_APP_OTA_1, "ota_1");
    const esp_partition_t *nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
        ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!a || !b || !next || !nvs || a->size != b->size || next->size != a->size ||
        a->address != 0x20000 || b->address != a->address + a->size ||
        nvs->address != b->address + b->size || nvs->size != 0x20000 ||
        (next->address != a->address && next->address != b->address)) return 0;
#if CONFIG_ESPTOOLPY_FLASHSIZE_16MB
    const uint32_t expected = CTG1_SLOT_16;
#elif CONFIG_ESPTOOLPY_FLASHSIZE_8MB
    const uint32_t expected = CTG1_SLOT_8;
#elif CONFIG_ESPTOOLPY_FLASHSIZE_4MB
    const uint32_t expected = CTG1_SLOT_4;
#else
    const uint32_t expected = 0;
#endif
    return next->size == expected ? expected : 0;
}
