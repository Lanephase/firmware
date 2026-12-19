/* The Wi-Fi radio: promiscuous capture into Rust, and the raw TX worker with
 * its optional Lab observation. This file holds the private driver ABI. */
#include "sdkconfig.h"
#include "radio.h"
#include "platform.h"
#include "lp_ble.h"
#include "tx_custom.h"
#include "usb_link.h"
#include "esp_check.h"
#include "esp_idf_version.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/modem_syscon_ll.h"

#if !CONFIG_IDF_TARGET_ESP32C5
#error "This radio adapter requires ESP32-C5"
#endif
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(6, 1, 1)
#error "Use ESP-IDF 6.1.1; the private radio ABI must be verified before an SDK upgrade"
#endif

#define TAG "lp-radio"
#define RADIO_QUEUE_CAPACITY 1

void phy_change_channel(int channel, int arg1, int arg2, int ht_mode);
void phy_11p_set(int enable, int arg);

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
static QueueHandle_t radio_queue;
#endif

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
            if (job.usb ? !lp_usb_connected() : !lp_ble_session_ready(job.epoch)) {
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
esp_err_t lp_radio_start(void) {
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

esp_err_t lp_radio_init(void)
{
#if !CONFIG_LP_RX_ONLY
    radio_queue = xQueueCreate(RADIO_QUEUE_CAPACITY, sizeof(radio_job_t));
    if (!radio_queue) return ESP_ERR_NO_MEM;
    if (xTaskCreate(radio_worker, "radio-tx", 4096, NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
#endif
    return ESP_OK;
}
