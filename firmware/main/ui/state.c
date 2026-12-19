#include "ui_internal.h"

#include <stdatomic.h>
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "../lp_nvs.h"
#include "nvs.h"

static const char *UI_NAMESPACE = LP_NVS_UI_NAMESPACE;
static const char *OTA_CANDIDATE = LP_NVS_UI_OTA_CANDIDATE;

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static lp_ui_state_t live;
static _Atomic bool display_ready;
static _Atomic bool touch_ready;
_Atomic lp_language_t ui_configured_language;

void ui_state_publish(bool touch)
{
    atomic_store(&display_ready, true);
    atomic_store(&touch_ready, touch);
}

bool lp_ui_needs_language(void)
{
    return lp_ui_has_input() && atomic_load(&ui_configured_language) == LP_LANG_UNSET;
}

uint32_t ui_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

lp_ui_state_t ui_snapshot(void)
{
    portENTER_CRITICAL(&state_lock);
    lp_ui_state_t result = live;
    portEXIT_CRITICAL(&state_lock);
    return result;
}

bool lp_ui_has_display(void) { return atomic_load(&display_ready); }

bool lp_ui_has_touch(void) { return atomic_load(&touch_ready); }

bool lp_ui_has_status_light(void) {
    return lp_ui_has_display() && ui.board.set_status_light != NULL;
}

bool lp_ui_has_input(void)
{
    return lp_ui_has_touch() || (lp_ui_has_display() && ui.board.key_down != NULL);
}

bool lp_ui_has_backlight(void)
{
    return lp_ui_has_display() && ui.board.set_brightness != NULL;
}

void lp_ui_pairing_changed(lp_ui_pairing_t state)
{
    if (!lp_ui_has_display()) return;
    uint32_t now = ui_now_ms();
    portENTER_CRITICAL(&state_lock);
    if (state.link == LP_LINK_CONNECTED && live.pairing.link != LP_LINK_CONNECTED) {
        live.connected_since_ms = now;
    }
    live.pairing = state;
    portEXIT_CRITICAL(&state_lock);
}

void lp_ui_packets(uint32_t pps)
{
    if (!lp_ui_has_display()) return;
    portENTER_CRITICAL(&state_lock);
    live.packets_per_second = pps;
    portEXIT_CRITICAL(&state_lock);
}

void lp_ui_update(lp_ui_ota_t state, uint32_t received, uint32_t total)
{
    if (!lp_ui_has_display()) return;
    uint8_t percent = lp_ui_progress(received, total);
    portENTER_CRITICAL(&state_lock);
    live.ota = state;
    live.ota_percent = percent;
    portEXIT_CRITICAL(&state_lock);
}

void lp_ui_track_ota(uint8_t subtype)
{
    if (!lp_ui_has_display()) return;
    nvs_handle_t nvs;
    if (nvs_open(UI_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (nvs_set_u8(nvs, OTA_CANDIDATE, subtype) == ESP_OK) (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static void clear_candidate(void)
{
    nvs_handle_t nvs;
    if (nvs_open(UI_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (nvs_erase_key(nvs, OTA_CANDIDATE) == ESP_OK) (void)nvs_commit(nvs);
    nvs_close(nvs);
}

void lp_ui_check_ota(void)
{
    if (!lp_ui_has_display()) return;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        lp_ui_update(LP_OTA_BOOTING, 0, 0);
        return;
    }
    nvs_handle_t nvs;
    if (nvs_open(UI_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;
    uint8_t subtype;
    esp_err_t found = nvs_get_u8(nvs, OTA_CANDIDATE, &subtype);
    nvs_close(nvs);
    if (found != ESP_OK) return;
    const esp_partition_t *candidate = esp_partition_find_first(ESP_PARTITION_TYPE_APP, subtype, NULL);
    if (candidate && candidate->address != running->address &&
        esp_ota_get_state_partition(candidate, &state) == ESP_OK &&
        (state == ESP_OTA_IMG_ABORTED || state == ESP_OTA_IMG_INVALID)) {
        lp_ui_update(LP_OTA_ROLLBACK, 0, 0);
    }
    clear_candidate();
}

void lp_ui_confirm_ota(void)
{
    if (!lp_ui_has_display()) return;
    clear_candidate();
    lp_ui_update(LP_OTA_IDLE, 0, 0);
}
