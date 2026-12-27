/* ESP-IDF ABI boundary. Rust owns framing, input parsing and packet lifetime.
 * This file starts the drivers and joins the transports (usb_link.c, lp_ble.c)
 * and the radio (radio.c) to the Rust runtime. */
#include "sdkconfig.h"
#include "platform.h"
#if CONFIG_LP_CCA_PROBE
#include "lp_cca.h"
#endif
#include "ctg1.h"
#include "ble_ingress.h"
#include "lp_ble.h"
#include "lp_logger.h"
#include "radio.h"
#include "usb_link.h"
#include "ui/ui.h"
#include "settings.h"
#include <string.h>
#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_ota_ops.h"
#include "boot_fault.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <stdio.h>
#include "esp_system.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#ifndef CONFIG_LP_LED_ACTIVE_LOW
#define CONFIG_LP_LED_ACTIVE_LOW 0
#endif
#ifndef CONFIG_LP_ANTENNA_EXTERNAL
#define CONFIG_LP_ANTENNA_EXTERNAL 0
#endif

#define TAG "lp-rs"
#define LP_EMIT_USB_DROPPED 0x01u
#define LP_EMIT_BLE_DROPPED 0x02u
static TaskHandle_t executor_task;
static esp_timer_handle_t stats_timer;
#if CONFIG_LP_LED_ENABLED
static esp_timer_handle_t led_timer;
static _Atomic bool led_active;
#endif
static bool ble_discard;

/* C5 is single-core. Save/restore the interrupt level, including nested calls.
 * These are the same primitives used by the IDF RISC-V critical sections. */
uint32_t lp_platform_enter(void) { return portSET_INTERRUPT_MASK_FROM_ISR(); }
void lp_platform_exit(uint32_t state) { portCLEAR_INTERRUPT_MASK_FROM_ISR(state); }
void lp_platform_wake(void) { if (executor_task) xTaskNotifyGive(executor_task); }
void lp_platform_wait(void) { (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY); }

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

uint32_t lp_platform_emit(const uint8_t *data, size_t len, bool control, bool usb_only) {
    uint32_t dropped = 0;
    if (len > LP_ENCODED_MAX) return LP_EMIT_USB_DROPPED | (usb_only ? 0u : LP_EMIT_BLE_DROPPED);
    if (!lp_usb_emit(data, len, control)) dropped |= LP_EMIT_USB_DROPPED;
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
    lp_usb_stats(out);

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

// Only accessed during startup, from the single executor, or on fatal abort.
static RTC_NOINIT_ATTR volatile lp_retained_t retained;
static uint32_t startup_step;
static bool recovery;

static void remember_fault(esp_err_t err) {
    multi_heap_info_t heap;
    heap_caps_get_info(&heap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    lp_fault_write(&retained, (lp_fault_t){ .step = startup_step, .error = (uint32_t)err,
        .free_bytes = heap.total_free_bytes, .largest = heap.largest_free_block,
        .minimum = heap.minimum_free_bytes });
    fprintf(stderr, "Lanephase boot step %u failed: 0x%x, internal %u/%u/%u\n",
            (unsigned)startup_step, (unsigned)err, (unsigned)heap.total_free_bytes,
            (unsigned)heap.largest_free_block, (unsigned)heap.minimum_free_bytes);
}

_Noreturn void lp_platform_panic(uint32_t line, const char *message) {
    // Panic may originate inside the allocator. Do not query heap or take a lock.
    lp_fault_write(&retained, (lp_fault_t){.step = 255, .line = line});
    esp_system_abort(message);
}

bool lp_platform_fault(uint32_t *words) {
    if (!lp_fault_valid(&retained)) return false;
    lp_fault_t fault = retained.fault;
    words[0] = recovery ? 1 : 0;
    memcpy(words + 1, &fault, sizeof(fault));
    return true;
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
    startup_step = 4;
    ESP_RETURN_ON_ERROR(lp_usb_install(), TAG, "USB");
#if CONFIG_LP_LED_ENABLED
    const gpio_config_t led = { .pin_bit_mask = 1ULL << CONFIG_LP_LED_GPIO, .mode = GPIO_MODE_OUTPUT };
    startup_step = 5;
    ESP_RETURN_ON_ERROR(gpio_config(&led), TAG, "LED");
    led_off(NULL);
    const esp_timer_create_args_t timer = { .callback = led_off, .name = "lp-led" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer, &led_timer), TAG, "timer");
#endif
#if CONFIG_LP_ANTENNA_SWITCH
    const gpio_config_t antenna = { .pin_bit_mask = 1ULL << CONFIG_LP_ANTENNA_SWITCH_GPIO, .mode = GPIO_MODE_OUTPUT };
    startup_step = 6;
    ESP_RETURN_ON_ERROR(gpio_config(&antenna), TAG, "antenna");
    ESP_RETURN_ON_ERROR(gpio_set_level(CONFIG_LP_ANTENNA_SWITCH_GPIO, CONFIG_LP_ANTENNA_EXTERNAL ? 1 : 0), TAG, "antenna");
#endif
    const esp_timer_create_args_t stats = { .callback = statistics_tick, .name = "lp-stats" };
    startup_step = 7;
    ESP_RETURN_ON_ERROR(esp_timer_create(&stats, &stats_timer), TAG, "stats timer");
    startup_step = 8;
    ESP_RETURN_ON_ERROR(lp_usb_start(), TAG, "USB tasks");
    startup_step = 9;
    ESP_RETURN_ON_ERROR(lp_radio_init(), TAG, "radio worker");
    startup_step = 10;
    ESP_RETURN_ON_ERROR(lp_ble_init(ble_rx), TAG, "BLE");
    startup_step = 11;
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(stats_timer, 1000000), TAG, "stats start");
    startup_step = 12;
    ESP_RETURN_ON_ERROR(lp_radio_start(), TAG, "Wi-Fi");
#if CONFIG_LP_CCA_PROBE
    startup_step = 13;
    ESP_RETURN_ON_ERROR(lp_cca_start(), TAG, "CCA probe");
#endif
    lp_logger_init();
    if (ota_pending_verification()) {
        startup_step = 14;
        const int64_t deadline = esp_timer_get_time() + 5000000;
        while (!lp_ble_host_ready() && esp_timer_get_time() < deadline) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!lp_ble_host_ready() || esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
            return ESP_FAIL;
        }
        lp_ui_confirm_ota();
    }
    return ESP_OK;
}
int32_t lp_platform_start(void) {
    esp_err_t err = start_drivers();
    if (err == ESP_OK) return ESP_OK;
    remember_fault(err);
    reject_pending_ota();
    lp_ui_pairing_changed((lp_ui_pairing_t){ .link = LP_LINK_ERROR });
    // Only poll the executor when both transports and the timer have started.
    // Earlier failures require USB ROM recovery. Never erase owner storage.
    if (startup_step < 12) {
        for (;;) vTaskDelay(portMAX_DELAY);
    }
    recovery = true;
    return err;
}

void app_main(void) {
    executor_task = xTaskGetCurrentTaskHandle();
    esp_log_level_set("*", ESP_LOG_NONE);
    if (esp_reset_reason() == ESP_RST_POWERON) retained.valid = 0;
    startup_step = 1;
    esp_err_t err = esp_event_loop_create_default();
    if (err == ESP_OK) {
        startup_step = 2;
        err = nvs_flash_init();
    }
    if (err == ESP_OK) {
        startup_step = 3;
        if (!lp_settings_init()) err = ESP_FAIL;
    }
    lp_ui_start();
    if (err != ESP_OK) {
        lp_ui_pairing_changed((lp_ui_pairing_t){ .link = LP_LINK_ERROR });
        remember_fault(err);
        reject_pending_ota();
        executor_task = NULL;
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
