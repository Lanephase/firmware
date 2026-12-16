#include "ui.h"
#include "display.h"
#include "lp_ble.h"
#include "../settings.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_lvgl_port.h"
#include "esp_rom_sys.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "src/libs/qrcode/qrcodegen.h"

enum {
    INK = 0x101916, SURFACE = 0x192622, DIVIDER = 0x34453E, TEXT = 0xf2f7f1,
    MUTED = 0xa9bdb1, LIME = 0xc9f467, MINT = 0x78e4af, AMBER = 0xffcf73, RED = 0xff8e86,
    WIDTH = 240, HEIGHT = 280, QR_VERSION = 6, QR_MARGIN = 4,
};
static const char *UI_NAMESPACE = "lp-ui";
static const char *OTA_CANDIDATE = "ota-slot";
static const char PAIR_PREFIX[] = "lanephase://pair/";
extern const uint8_t logo_pixels[] asm("_binary_lanephase_mark_rgb565_start");

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static lp_ui_state_t live;
static _Atomic bool display_ready;
static _Atomic bool touch_ready;
static _Atomic lp_language_t configured_language;
static lp_language_t language;
static uint32_t observed_settings_revision;
static lp_language_t observed_settings_language;

enum menu_page {
    MENU_INDEX, MENU_OVERVIEW, MENU_RADIO, MENU_BLUETOOTH, MENU_DISPLAY,
    MENU_LANGUAGE, MENU_SYSTEM, MENU_FIRMWARE, MENU_CONFIRM,
};

enum menu_command { MENU_COMMAND_NONE, MENU_COMMAND_RESTART = 1,
                    MENU_COMMAND_FORGET_PAIRING = 2, MENU_COMMAND_FACTORY_RESET = 3 };

bool lp_ui_needs_language(void)
{
    return lp_ui_has_touch() && atomic_load(&configured_language) == LP_LANG_UNSET;
}

static void load_language(void)
{
    lp_settings_t settings = lp_settings_get();
    observed_settings_revision = settings.revision;
    observed_settings_language = settings.language;
    atomic_store(&configured_language,
                 lp_language_index(settings.language) >= 0 ? settings.language : LP_LANG_UNSET);
}
/* All LVGL objects and navigation are owned by the LVGL task. */
static struct {
    lp_ui_display_t board;
    lv_obj_t *screen, *line[3], *progress;
    lv_obj_t *menu_line[8];
    lv_draw_buf_t *qr_buffer;
    uint32_t qr_deadline, comparison_token;
    lv_image_dsc_t logo;
    bool details, drawn, dimmed, sleeping, suppress_touch;
    bool menu_open;
    enum menu_page menu_page, confirm_return_page;
    enum menu_command menu_command;
    unsigned menu_language_index;
    char menu_notice[48];
    uint32_t last_touch_ms;
    lv_indev_read_cb_t original_touch_read;
    lp_ui_screen_t active;
    unsigned scale;
    int x_offset, y_offset;
    char device[12], version[32];
} ui;

struct view {
    const char *heading, *caption, *title, *body;
    uint32_t color;
};

struct translation {
    const char *compare, *yes, *no;
    const char *prompt, *firmware, *board, *pair, *keep_on, *boot;
    const char *select_device, *passcode, *reception, *duration, *rx, *rate, *no_radio;
    const char *menu_title, *menu_confirm, *menu_cancel;
    const char *menu_sync, *menu_on, *menu_off, *menu_never, *menu_seconds;
    const char *menu_brightness, *menu_dim, *menu_sleep, *menu_always_on;
    const char *menu_status, *menu_connected, *menu_disconnected, *menu_ready, *menu_waiting;
    const char *menu_pairing, *menu_error, *menu_forget, *menu_restart, *menu_factory_reset;
    const char *menu_confirm_forget, *menu_confirm_restart, *menu_confirm_factory_reset;
    const char *menu_update_ready, *menu_update_receiving;
    const char *menu_update_verifying, *menu_update_staged, *menu_update_rejected;
    const char *menu_update_interrupted, *menu_update_rollback;
    const char *menu_families[6];
    const char *menu_items[7];
    const char *actions[LP_ACTION_RESTART + 1];
    struct view views[LP_SCREEN_LANGUAGE + 1];
};

#include "translations.inc"
static const struct translation *copy = &translations[0];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static lp_ui_state_t snapshot(void)
{
    portENTER_CRITICAL(&state_lock);
    lp_ui_state_t result = live;
    portEXIT_CRITICAL(&state_lock);
    return result;
}

bool lp_ui_has_display(void) { return atomic_load(&display_ready); }
bool lp_ui_has_touch(void) { return atomic_load(&touch_ready); }
bool lp_ui_has_backlight(void)
{
    return lp_ui_has_display() && ui.board.set_brightness != NULL;
}

void lp_ui_pairing_changed(lp_ui_pairing_t state)
{
    if (!lp_ui_has_display()) return;
    uint32_t now = now_ms();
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

static int unit(int n) { return (n * (int)ui.scale + 500) / 1000; }

LV_FONT_DECLARE(lp_12)
LV_FONT_DECLARE(lp_14)
LV_FONT_DECLARE(lp_16)
LV_FONT_DECLARE(lp_20)
LV_FONT_DECLARE(lp_24)

static const lv_font_t *font(unsigned px)
{
    static const struct { unsigned px; const lv_font_t *face; } fonts[] = {
        {12, &lv_font_montserrat_12}, {14, &lv_font_montserrat_14},
        {16, &lv_font_montserrat_16}, {20, &lv_font_montserrat_20},
        {24, &lv_font_montserrat_24}, {28, &lv_font_montserrat_28},
        {36, &lv_font_montserrat_36}, {44, &lv_font_montserrat_44},
        {48, &lv_font_montserrat_48},
    };
    unsigned size = unit((int)px);
    const lv_font_t *result = fonts[0].face;
    for (size_t i = 1; i < sizeof(fonts) / sizeof(*fonts); ++i) {
        if (fonts[i].px > size) break;
        result = fonts[i].face;
    }
    static lv_font_t extended[5];
    static const lv_font_t *const extra[] = { &lp_12, &lp_14, &lp_16, &lp_20, &lp_24 };
    for (unsigned i = 0; i < 5; ++i) {
        if (result != fonts[i].face) continue;
        if (!extended[i].fallback) {
            extended[i] = *result;
            extended[i].fallback = extra[i];
        }
        return &extended[i];
    }
    return result;
}

static void place(lv_obj_t *obj, int x, int y)
{
    lv_obj_set_pos(obj, ui.x_offset + unit(x), ui.y_offset + unit(y));
}

static lv_obj_t *box(int x, int y, int w, int h, int radius, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(ui.screen);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    place(obj, x, y);
    lv_obj_set_size(obj, unit(w), unit(h));
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_radius(obj, unit(radius), 0);
    return obj;
}

static lv_obj_t *label(int x, int y, int width, unsigned px, uint32_t color,
                       lv_text_align_t alignment, const char *text)
{
    lv_obj_t *obj = lv_label_create(ui.screen);
    place(obj, x, y);
    lv_obj_set_width(obj, unit(width));
    lv_obj_set_style_text_font(obj, font(px), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(obj, alignment, 0);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_WRAP);
    lv_label_set_text(obj, text);
    return obj;
}

static void logo(int x, int y, int width)
{
    lv_obj_t *obj = lv_image_create(ui.screen);
    place(obj, x, y);
    lv_image_set_src(obj, &ui.logo);
    lv_image_set_pivot(obj, 0, 0);
    lv_image_set_scale(obj, unit(width) * LV_SCALE_NONE / ui.logo.header.w);
}

static bool ota_locks_menu(const lp_ui_state_t *state)
{
    return state->ota != LP_OTA_IDLE || state->pairing.comparison_token != 0;
}

static void menu_header_click(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = snapshot();
    if (!ui.board.touch || lp_ui_needs_language() || ota_locks_menu(&state)) return;
    ui.menu_open = !ui.menu_open;
    ui.menu_page = MENU_INDEX;
    ui.menu_command = MENU_COMMAND_NONE;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void menu_navigate_click(lv_event_t *event)
{
    (void)event;
    if (ui.menu_page == MENU_INDEX) {
        ui.menu_open = false;
    } else if (ui.menu_page == MENU_CONFIRM) {
        ui.menu_page = ui.confirm_return_page;
        ui.menu_command = MENU_COMMAND_NONE;
    } else {
        ui.menu_page = MENU_INDEX;
    }
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void header(uint32_t color)
{
    const int pad = ui.board.corner_inset;
    logo(11 + pad, 9, pad ? 18 : 21);
    label(37 + pad - (pad ? 4 : 0), pad ? 10 : 9, 80 - pad, pad ? 12 : 14, TEXT, LV_TEXT_ALIGN_LEFT, "Lanephase");
    label(125 - pad, 10, 56, 12, MUTED, LV_TEXT_ALIGN_RIGHT, ui.device);
    box(187 - pad, 11, 12, 12, 6, color);
    box(12, 28, 216, 1, 0, DIVIDER);
    const lp_ui_state_t state = snapshot();
    if (!ui.board.touch || lp_ui_needs_language() || ota_locks_menu(&state)) return;
    lv_obj_t *target = box(203 - pad, 3, 34 + pad, 25, 4, INK);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(SURFACE), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, menu_header_click, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < 3; ++i) box(213 - pad, 10 + i * 6, 14, 2, 1, color);
}

static const char *menu_page_title(enum menu_page page)
{
    switch (page) {
        case MENU_INDEX: return copy->menu_title;
        case MENU_OVERVIEW: return copy->menu_items[0];
        case MENU_RADIO: return copy->menu_items[1];
        case MENU_BLUETOOTH: return copy->menu_items[2];
        case MENU_DISPLAY: return copy->menu_items[3];
        case MENU_LANGUAGE: return copy->menu_items[4];
        case MENU_SYSTEM: return copy->menu_items[5];
        case MENU_FIRMWARE: return copy->menu_items[6];
        case MENU_CONFIRM: return copy->menu_items[ui.confirm_return_page == MENU_BLUETOOTH ? 2 : 5];
    }
    return copy->menu_title;
}

static void menu_header(void)
{
    const int pad = ui.board.corner_inset;
    logo(11 + pad, 9, pad ? 18 : 21);
    label(37 + pad, 9, 155 - 2 * pad, 14, TEXT, LV_TEXT_ALIGN_LEFT, menu_page_title(ui.menu_page));
    box(12, 28, 216, 1, 0, DIVIDER);
    lv_obj_t *target = box(202 - pad, 3, 32 + pad, 25, 4, INK);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(SURFACE), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, menu_navigate_click, LV_EVENT_CLICKED, NULL);
    label(202 - pad, 7, 32, 16, MUTED, LV_TEXT_ALIGN_CENTER,
          ui.menu_page == MENU_INDEX ? "X" : "<");
}

static void click(lv_event_t *event)
{
    lp_ui_action_t action = (lp_ui_action_t)(uintptr_t)lv_event_get_user_data(event);
    lp_ui_state_t state = snapshot();
    if (action != lp_ui_action(lp_ui_screen(&state, ui.details, now_ms()), ui.board.touch)) return;
    switch (action) {
        case LP_ACTION_INFO:
            ui.details = true;
            if (state.ota >= LP_OTA_REJECTED) lp_ui_update(LP_OTA_IDLE, 0, 0);
            break;
        case LP_ACTION_BACK: ui.details = false; break;
        case LP_ACTION_PAIR: lp_ble_touch_enrollment(true); break;
        case LP_ACTION_CANCEL_PAIR: lp_ble_touch_enrollment(false); break;
        case LP_ACTION_RESTART: if (state.ota == LP_OTA_STAGED) esp_restart(); break;
        case LP_ACTION_NONE: break;
    }
}

static void button(lp_ui_screen_t screen, bool touch)
{
    lp_ui_action_t action = lp_ui_action(screen, touch);
    if (!action) return;
    bool pairing = screen == LP_SCREEN_PAIRING;
    int pad = ui.board.corner_inset / 2;
    int y = pairing ? 220 : 208;
    lv_obj_t *target = box(12 + pad, y, 216 - 2 * pad, 60 - pad, 12, pairing ? INK : SURFACE);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(target, click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_set_style_bg_color(target, lv_color_hex(DIVIDER), LV_STATE_PRESSED);
    if (pairing) box(12 + pad, 222, 216 - 2 * pad, 46, 12, SURFACE);
    const char *title = screen == LP_SCREEN_READY ? copy->pair : copy->actions[action];
    label(12, pairing ? 233 : 227, 216, 20, TEXT, LV_TEXT_ALIGN_CENTER, title);
}

/* Rasterize the URI to integer modules with four quiet modules on all sides. */
static bool qr_code(uint32_t passkey, bool numeric)
{
    enum { BUFFER = qrcodegen_BUFFER_LEN_FOR_VERSION(QR_VERSION) };
    uint8_t data[BUFFER], scratch[BUFFER];
    // Numeric Comparison generates its value only after connecting.
    char uri[sizeof(PAIR_PREFIX) + 7 + 1 + 6];
    if (strncmp(ui.device, "LP-", 3) != 0 || strlen(ui.device) != 7) return false;
    if (passkey > 999999u) return false;
    if (numeric) snprintf(uri, sizeof(uri), "%s%.7s", PAIR_PREFIX, ui.device);
    else snprintf(uri, sizeof(uri), "%s%.7s#%06" PRIu32, PAIR_PREFIX, ui.device, passkey);
    if (!qrcodegen_encodeText(uri, scratch, data, qrcodegen_Ecc_HIGH, QR_VERSION,
                              QR_VERSION, qrcodegen_Mask_AUTO, true)) return false;
    const int size = qrcodegen_getSize(data);
    const int module = unit(147) / (size + 2 * QR_MARGIN);
    if (module < 2) return false;
    const unsigned side = (unsigned)((size + 2 * QR_MARGIN) * module);
    ui.qr_buffer = lv_draw_buf_create(side, side, LV_COLOR_FORMAT_I1, LV_STRIDE_AUTO);
    if (!ui.qr_buffer) return false;
    lv_obj_t *qr = lv_canvas_create(ui.screen);
    lv_canvas_set_draw_buf(qr, ui.qr_buffer);
    lv_draw_buf_clear(ui.qr_buffer, NULL);
    lv_canvas_set_palette(qr, 0, lv_color32_make(0x10, 0x19, 0x16, 255));
    lv_canvas_set_palette(qr, 1, lv_color32_make(255, 255, 255, 255));
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (!qrcodegen_getModule(data, x, y)) continue;
            for (int dy = 0; dy < module; ++dy) {
                for (int dx = 0; dx < module; ++dx) {
                    lv_canvas_set_px(qr, (x + QR_MARGIN) * module + dx,
                                     (y + QR_MARGIN) * module + dy, lv_color_hex(1), LV_OPA_COVER);
                }
            }
        }
    }
    lv_obj_set_pos(qr, ui.x_offset + (numeric ? unit(120) - (int)side / 2 : unit(12) - QR_MARGIN * module), ui.y_offset + unit(numeric ? 54 : 60));
    return true;
}

static void finish_notice(void)
{
    box(12, 216, 216, 1, 0, DIVIDER);
    label(12, 229, 216, 16, TEXT, LV_TEXT_ALIGN_LEFT, copy->keep_on);
}

static void choose_language(lv_event_t *event)
{
    if (!lp_ui_needs_language()) return;
    lv_obj_t *roller = lv_event_get_user_data(event);
    lp_language_t id = lp_language_at(lv_roller_get_selected(roller));
    if (!id) return;
    lp_settings_t settings = lp_settings_get();
    settings.language = id;
    if (!lp_settings_set(settings)) return;
    settings = lp_settings_get();
    observed_settings_revision = settings.revision;
    observed_settings_language = settings.language;
    atomic_store(&configured_language, id);
#if CONFIG_LP_AUTO_PAIR_UNOWNED
    if (snapshot().pairing.link == LP_LINK_READY) lp_ble_touch_enrollment(true);
#endif
}

static void preview_language(lv_event_t *event)
{
    unsigned index = lv_roller_get_selected(lv_event_get_target(event));
    if (index < sizeof(translations) / sizeof(translations[0]))
        lv_label_set_text(lv_event_get_user_data(event), translations[index].prompt);
}

static bool save_settings(lp_settings_t settings)
{
    if (!lp_settings_set(settings)) return false;
    ui.menu_notice[0] = '\0';
    const lp_settings_t latest = lp_settings_get();
    observed_settings_revision = latest.revision;
    observed_settings_language = latest.language;
    ui.drawn = false;
    return true;
}

static void menu_select(lv_event_t *event)
{
    const lp_ui_state_t state = snapshot();
    if (!ui.menu_open || ota_locks_menu(&state)) return;
    enum menu_page next = (enum menu_page)(uintptr_t)lv_event_get_user_data(event);
    if (next == MENU_DISPLAY && !lp_ui_has_backlight()) return;
    ui.menu_page = next;
    ui.menu_notice[0] = '\0';
    if (ui.menu_page == MENU_LANGUAGE) {
        lp_settings_t settings = lp_settings_get();
        int index = lp_language_index(settings.language);
        ui.menu_language_index = index < 0 ? 0u : (unsigned)index;
    }
    ui.drawn = false;
}

static lv_obj_t *menu_button(int y, int height, const char *text, int px,
                             lv_event_cb_t callback, void *user_data)
{
    int pad = y + height >= 260 ? ui.board.corner_inset / 2 : 0;
    lv_obj_t *target = box(12 + pad, y, 216 - 2 * pad, height, 10, SURFACE);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(DIVIDER), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, callback, LV_EVENT_CLICKED, user_data);
    return label(22, y + (height - px - 2) / 2, 196, px, TEXT, LV_TEXT_ALIGN_LEFT, text);
}

static void menu_select_row(int index, int y, const char *text)
{
    menu_button(y, 28, text, 14, menu_select, (void *)(uintptr_t)index);
}

static void menu_index(void)
{
    static const enum menu_page pages[] = {
        MENU_OVERVIEW, MENU_RADIO, MENU_BLUETOOTH, MENU_DISPLAY,
        MENU_LANGUAGE, MENU_SYSTEM, MENU_FIRMWARE,
    };
    int row = 0;
    for (unsigned i = 0; i < sizeof(pages) / sizeof(pages[0]); ++i) {
        if (pages[i] == MENU_DISPLAY && !lp_ui_has_backlight()) continue;
        menu_select_row(pages[i], 36 + row * 32, copy->menu_items[i]);
        ++row;
    }
}

static void menu_card(int y, int height, const char *caption, int value_y,
                      unsigned value_font, lv_obj_t **value)
{
    box(12, y, 216, height, 8, SURFACE);
    label(24, y + 5, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, caption);
    *value = label(24, value_y, 192, value_font, TEXT, LV_TEXT_ALIGN_LEFT, "");
}

static const char *link_status(const lp_ui_state_t *state)
{
    switch (state->pairing.link) {
        case LP_LINK_CONNECTED: return copy->menu_connected;
        case LP_LINK_WAITING: return copy->menu_waiting;
        case LP_LINK_PAIRING:
        case LP_LINK_SECURING: return copy->menu_pairing;
        case LP_LINK_READY:
        case LP_LINK_EXPIRED:
        case LP_LINK_FAILED: return copy->menu_ready;
        case LP_LINK_BOOT: return copy->boot;
        case LP_LINK_USB_REQUIRED:
        case LP_LINK_USB_OPEN: return copy->menu_waiting;
        case LP_LINK_ERROR: return copy->menu_error;
    }
    return copy->menu_disconnected;
}

static void menu_overview(void)
{
    menu_card(38, 53, copy->menu_status, 59, 16, &ui.menu_line[0]);
    menu_card(98, 53, copy->reception, 119, 20, &ui.menu_line[1]);
    menu_card(158, 53, copy->duration, 179, 20, &ui.menu_line[2]);
}

static void menu_radio(void)
{
    box(12, 38, 216, 45, 8, SURFACE);
    label(24, 43, 110, 12, MUTED, LV_TEXT_ALIGN_LEFT, copy->reception);
    ui.menu_line[0] = label(24, 60, 192, 20, LIME, LV_TEXT_ALIGN_LEFT, "");
    uint32_t counts[6] = {0};
    lp_settings_counts(counts);
    for (unsigned i = 0; i < 6; ++i) {
        int y = 88 + (int)i * 28;
        label(18, y, 120, 14, MUTED, LV_TEXT_ALIGN_LEFT, copy->menu_families[i]);
        ui.menu_line[i + 1] = label(142, y, 80, 14, TEXT, LV_TEXT_ALIGN_RIGHT, "");
    }
}

static void menu_forget_click(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = snapshot();
    if (!ui.menu_open || ota_locks_menu(&state)) return;
    ui.confirm_return_page = MENU_BLUETOOTH;
    ui.menu_command = MENU_COMMAND_FORGET_PAIRING;
    ui.menu_page = MENU_CONFIRM;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void menu_bluetooth(const lp_ui_state_t *state)
{
    menu_card(42, 72, copy->menu_status, 64, 16, &ui.menu_line[0]);
    menu_button(130, 48, copy->menu_forget, 14, menu_forget_click, NULL);
    if (ui.menu_notice[0])
        label(18, 188, 204, 14, RED, LV_TEXT_ALIGN_LEFT, ui.menu_notice);
    (void)state;
}

static void menu_set_display(lv_event_t *event)
{
    const lp_ui_state_t state = snapshot();
    if (!lp_ui_has_backlight() || ota_locks_menu(&state)) return;
    const int encoded = (int)(uintptr_t)lv_event_get_user_data(event);
    const unsigned setting = (unsigned)encoded / 2u;
    const bool increment = (encoded & 1) != 0;
    lp_settings_t settings = lp_settings_get();
    if (setting == 0) {
        int value = settings.brightness;
        value += increment ? 10 : -10;
        if (value < 10) value = 100;
        if (value > 100) value = 10;
        settings.brightness = (uint8_t)value;
    } else if (setting == 1) {
        static const uint8_t values[] = {0, 15, 30, 60, 120};
        unsigned index = 0;
        while (index + 1 < sizeof(values) && values[index] != settings.dim) ++index;
        index = (index + sizeof(values) + (increment ? 1u : sizeof(values) - 1u)) % sizeof(values);
        settings.dim = values[index];
    } else {
        static const uint16_t values[] = {0, 30, 60, 120, 240};
        unsigned index = 0;
        while (index + 1 < sizeof(values) / sizeof(values[0]) && values[index] != settings.sleep) ++index;
        index = (index + (sizeof(values) / sizeof(values[0])) +
                 (increment ? 1u : sizeof(values) / sizeof(values[0]) - 1u)) %
                (sizeof(values) / sizeof(values[0]));
        settings.sleep = values[index];
    }
    if (save_settings(settings)) {
        ui.last_touch_ms = now_ms();
        if (ui.board.set_brightness && !ui.dimmed && !ui.sleeping)
            ui.board.set_brightness(settings.brightness);
    }
}

static void menu_adjust_button(int x, int y, const char *text, unsigned setting, bool increment)
{
    lv_obj_t *target = box(x, y, 28, 28, 6, DIVIDER);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(MUTED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, menu_set_display, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)(setting * 2u + (increment ? 1u : 0u)));
    label(x, y + 5, 28, 16, TEXT, LV_TEXT_ALIGN_CENTER, text);
}

static void format_timeout(char *buffer, size_t size, uint32_t seconds)
{
    if (!seconds) snprintf(buffer, size, "%s", copy->menu_never);
    else snprintf(buffer, size, "%" PRIu32 " %s", seconds, copy->menu_seconds);
}

static void menu_always_on(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = snapshot();
    if (ota_locks_menu(&state)) return;
    lp_settings_t settings = lp_settings_get();
    settings.dim = settings.sleep = 0;
    if (!save_settings(settings)) {
        snprintf(ui.menu_notice, sizeof(ui.menu_notice), "%s", copy->menu_error);
        ui.drawn = false;
    }
}

static void menu_display(const lp_settings_t *settings)
{
    const int ys[] = {40, 100, 160};
    const char *names[] = {copy->menu_brightness, copy->menu_dim, copy->menu_sleep};
    char values[3][24];
    snprintf(values[0], sizeof(values[0]), "%u%%", (unsigned)settings->brightness);
    format_timeout(values[1], sizeof(values[1]), settings->dim);
    format_timeout(values[2], sizeof(values[2]), settings->sleep);
    for (unsigned i = 0; i < 3; ++i) {
        box(12, ys[i], 216, 48, 8, SURFACE);
        label(22, ys[i] + 4, 130, 14, MUTED, LV_TEXT_ALIGN_LEFT, names[i]);
        label(22, ys[i] + 24, 128, 16, TEXT, LV_TEXT_ALIGN_LEFT, values[i]);
        menu_adjust_button(163, ys[i] + 10, "-", i, false);
        menu_adjust_button(195, ys[i] + 10, "+", i, true);
    }
    if (settings->dim || settings->sleep)
        menu_button(216, 32, copy->menu_always_on, 14, menu_always_on, NULL);
    else
        label(22, 224, 196, 14, LIME, LV_TEXT_ALIGN_CENTER, copy->menu_always_on);
}

static void set_menu_line(size_t index, const char *value)
{
    lv_obj_t *object = ui.menu_line[index];
    if (object && strcmp(value, lv_label_get_text(object)) != 0)
        lv_label_set_text(object, value);
}

static void menu_language_preview(lv_event_t *event)
{
    const lp_ui_state_t state = snapshot();
    if (ota_locks_menu(&state)) return;
    const unsigned index = lv_roller_get_selected(lv_event_get_target(event));
    if (index >= sizeof(translations) / sizeof(translations[0])) return;
    ui.menu_language_index = index;
    lv_label_set_text(lv_event_get_user_data(event), translations[index].prompt);
}

static void menu_language_toggle(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = snapshot();
    if (ota_locks_menu(&state)) return;
    lp_settings_t settings = lp_settings_get();
    settings.automatic = !settings.automatic;
    if (lp_settings_set(settings)) {
        const lp_settings_t latest = lp_settings_get();
        observed_settings_revision = latest.revision;
        observed_settings_language = latest.language;
        if (!ui.menu_line[0]) return;
        char text[64];
        snprintf(text, sizeof(text), "%s: %s", copy->menu_sync,
                 settings.automatic ? copy->menu_on : copy->menu_off);
        lv_label_set_text(ui.menu_line[0], text);
    }
}

static void menu_language_save(lv_event_t *event)
{
    const lp_ui_state_t state = snapshot();
    if (ota_locks_menu(&state)) return;
    lv_obj_t *roller = lv_event_get_user_data(event);
    const lp_language_t id = lp_language_at(lv_roller_get_selected(roller));
    if (lp_language_index(id) < 0) return;
    lp_settings_t settings = lp_settings_get();
    if (id != settings.language) settings.automatic = false;
    settings.language = id;
    if (save_settings(settings)) {
        atomic_store(&configured_language, id);
        ui.menu_language_index = (unsigned)lp_language_index(id);
    }
}

static void menu_language(const lp_settings_t *settings)
{
    lv_obj_t *preview = label(12, 40, 216, 14, MUTED, LV_TEXT_ALIGN_CENTER, copy->prompt);
    lv_obj_t *roller = lv_roller_create(ui.screen);
    lv_obj_remove_style_all(roller);
    place(roller, 12, 60);
    lv_obj_set_width(roller, unit(216));
    lv_obj_set_height(roller, unit(118));
    lv_obj_set_style_text_font(roller, font(20), 0);
    lv_obj_set_style_text_align(roller, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(roller, unit(12), 0);
    lv_obj_set_style_text_color(roller, lv_color_hex(MUTED), 0);
    lv_obj_set_style_bg_color(roller, lv_color_hex(SURFACE), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_radius(roller, unit(8), LV_PART_SELECTED);
    lv_obj_set_style_text_color(roller, lv_color_hex(LIME), LV_PART_SELECTED);
    lv_obj_set_style_anim_duration(roller, 120, 0);
    lv_roller_set_options(roller, language_names, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(roller, 3);
    unsigned index = settings->language ? (unsigned)lp_language_index(settings->language) : 0;
    if (index >= sizeof(translations) / sizeof(translations[0])) index = 0;
    ui.menu_language_index = index;
    lv_roller_set_selected(roller, index, LV_ANIM_OFF);
    lv_obj_add_event_cb(roller, menu_language_preview, LV_EVENT_VALUE_CHANGED, preview);

    char sync[64];
    snprintf(sync, sizeof(sync), "%s: %s", copy->menu_sync,
             settings->automatic ? copy->menu_on : copy->menu_off);
    ui.menu_line[0] = menu_button(185, 34, sync, 14, menu_language_toggle, NULL);
    menu_button(226, 38, copy->menu_confirm, 14, menu_language_save, roller);
}

static void menu_system_command(lv_event_t *event)
{
    const enum menu_command command = (enum menu_command)(uintptr_t)lv_event_get_user_data(event);
    const lp_ui_state_t state = snapshot();
    if (!ui.menu_open || ota_locks_menu(&state) || command == MENU_COMMAND_NONE) return;
    ui.confirm_return_page = MENU_SYSTEM;
    ui.menu_command = command;
    ui.menu_page = MENU_CONFIRM;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void menu_system(void)
{
    box(12, 38, 216, 58, 8, SURFACE);
    label(22, 43, 70, 14, MUTED, LV_TEXT_ALIGN_LEFT, copy->firmware);
    label(94, 43, 124, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.version);
    label(22, 68, 60, 14, MUTED, LV_TEXT_ALIGN_LEFT, copy->board);
    label(86, 68, 132, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.board.board_name);
    menu_button(108, 42, copy->menu_restart, 14, menu_system_command,
                (void *)(uintptr_t)MENU_COMMAND_RESTART);
    menu_button(158, 48, copy->menu_factory_reset, 14, menu_system_command,
                (void *)(uintptr_t)MENU_COMMAND_FACTORY_RESET);
}

static const char *ota_status(lp_ui_ota_t ota)
{
    switch (ota) {
        case LP_OTA_IDLE: return copy->menu_update_ready;
        case LP_OTA_RECEIVING: return copy->menu_update_receiving;
        case LP_OTA_VERIFYING: return copy->menu_update_verifying;
        case LP_OTA_STAGED: return copy->menu_update_staged;
        case LP_OTA_BOOTING: return copy->menu_update_receiving;
        case LP_OTA_REJECTED: return copy->menu_update_rejected;
        case LP_OTA_INTERRUPTED: return copy->menu_update_interrupted;
        case LP_OTA_ROLLBACK: return copy->menu_update_rollback;
    }
    return copy->menu_update_ready;
}

static void menu_firmware(const lp_ui_state_t *state)
{
    menu_card(42, 66, copy->menu_status, 66, 14, &ui.menu_line[0]);
    menu_card(122, 66, copy->firmware, 146, 20, &ui.menu_line[1]);
    set_menu_line(0, ota_status(state->ota));
    set_menu_line(1, ui.version);
}

static void menu_confirm_button(lv_event_t *event)
{
    const bool confirm = (uintptr_t)lv_event_get_user_data(event) != 0;
    if (!confirm) {
        ui.menu_page = ui.confirm_return_page;
        ui.menu_command = MENU_COMMAND_NONE;
        ui.drawn = false;
        return;
    }
    const lp_ui_state_t state = snapshot();
    if (ota_locks_menu(&state) || ui.menu_command == MENU_COMMAND_NONE) return;
    if (lp_settings_command((uint8_t)ui.menu_command)) {
        ui.menu_open = false;
        ui.menu_command = MENU_COMMAND_NONE;
        ui.drawn = false;
    } else {
        strncpy(ui.menu_notice, copy->menu_error, sizeof(ui.menu_notice) - 1);
        ui.menu_notice[sizeof(ui.menu_notice) - 1] = '\0';
        ui.drawn = false;
    }
}

static void menu_confirm(void)
{
    const char *message = ui.menu_command == MENU_COMMAND_FORGET_PAIRING ? copy->menu_confirm_forget :
                          ui.menu_command == MENU_COMMAND_FACTORY_RESET ? copy->menu_confirm_factory_reset :
                          copy->menu_confirm_restart;
    box(12, 48, 216, 104, 8, SURFACE);
    label(24, 65, 192, 16, TEXT, LV_TEXT_ALIGN_CENTER, message);
    if (ui.menu_notice[0]) label(24, 130, 192, 14, RED, LV_TEXT_ALIGN_CENTER, ui.menu_notice);
    const char *action = ui.menu_command == MENU_COMMAND_FORGET_PAIRING ? copy->menu_forget :
                         ui.menu_command == MENU_COMMAND_FACTORY_RESET ? copy->menu_factory_reset :
                         copy->menu_restart;
    menu_button(172, 38, action, 14, menu_confirm_button, (void *)(uintptr_t)1);
    menu_button(218, 38, copy->menu_cancel, 14, menu_confirm_button, NULL);
}

static void draw_menu(const lp_ui_state_t *state)
{
    menu_header();
    memset(ui.menu_line, 0, sizeof(ui.menu_line));
    if (ui.menu_page == MENU_INDEX) menu_index();
    else if (ui.menu_page == MENU_OVERVIEW) menu_overview();
    else if (ui.menu_page == MENU_RADIO) menu_radio();
    else if (ui.menu_page == MENU_BLUETOOTH) menu_bluetooth(state);
    else if (ui.menu_page == MENU_DISPLAY) {
        const lp_settings_t settings = lp_settings_get();
        menu_display(&settings);
    } else if (ui.menu_page == MENU_LANGUAGE) {
        const lp_settings_t settings = lp_settings_get();
        menu_language(&settings);
    } else if (ui.menu_page == MENU_SYSTEM) menu_system();
    else if (ui.menu_page == MENU_FIRMWARE) menu_firmware(state);
    else if (ui.menu_page == MENU_CONFIRM) menu_confirm();
    if (ui.menu_notice[0] && ui.menu_page != MENU_CONFIRM && ui.menu_page != MENU_BLUETOOTH)
        label(18, 248, 204, 12, RED, LV_TEXT_ALIGN_LEFT, ui.menu_notice);
}

static void draw_languages(void)
{
    lv_obj_t *prompt = label(12, 40, 216, 24, TEXT, LV_TEXT_ALIGN_LEFT, translations[0].prompt);
    lv_obj_t *roller = lv_roller_create(ui.screen);
    lv_obj_remove_style_all(roller);
    place(roller, 12, 76);
    lv_obj_set_width(roller, unit(216));
    lv_obj_set_style_text_font(roller, font(20), 0);
    lv_obj_set_style_text_align(roller, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(roller, unit(18), 0);
    lv_obj_set_style_text_color(roller, lv_color_hex(MUTED), 0);
    lv_obj_set_style_bg_color(roller, lv_color_hex(SURFACE), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_radius(roller, unit(10), LV_PART_SELECTED);
    lv_obj_set_style_text_color(roller, lv_color_hex(LIME), LV_PART_SELECTED);
    lv_obj_set_style_anim_duration(roller, 150, 0);
    lv_roller_set_options(roller, language_names, LV_ROLLER_MODE_INFINITE);
    lv_roller_set_visible_row_count(roller, 3);
    lv_obj_add_event_cb(roller, preview_language, LV_EVENT_VALUE_CHANGED, prompt);

    int pad = ui.board.corner_inset / 2;
    lv_obj_t *confirm = box(12 + pad, 212, 216 - 2 * pad, 54, 12, LIME);
    lv_obj_add_flag(confirm, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(confirm, lv_color_hex(MINT), LV_STATE_PRESSED);
    lv_obj_add_event_cb(confirm, choose_language, LV_EVENT_CLICKED, roller);
    label(12, 228, 216, 20, INK, LV_TEXT_ALIGN_CENTER, "OK");
}

static void compare_click(lv_event_t *event)
{
    uint32_t reply = (uint32_t)(uintptr_t)lv_event_get_user_data(event);
    lp_ble_compare(reply >> 1, (reply & 1u) != 0);
}

static void draw(lp_ui_screen_t screen, const lp_ui_state_t *state)
{
    lv_obj_clean(ui.screen);
    if (ui.qr_buffer) lv_draw_buf_destroy(ui.qr_buffer);
    ui.qr_buffer = NULL;
    memset(ui.line, 0, sizeof(ui.line));
    memset(ui.menu_line, 0, sizeof(ui.menu_line));
    ui.progress = NULL;
    if (ui.menu_open) {
        draw_menu(state);
        return;
    }
    const struct view *view = &copy->views[screen];
    if (screen == LP_SCREEN_LANGUAGE) {
        header(LIME);
        draw_languages();
        return;
    }
    if (screen == LP_SCREEN_BOOT) {
        logo(48, 70, 144);
        label(12, 160, 216, 36, TEXT, LV_TEXT_ALIGN_CENTER, "Lanephase");
        label(12, 201, 216, 16, MUTED, LV_TEXT_ALIGN_CENTER, copy->boot);
        return;
    }
    header(screen == LP_SCREEN_INFO && state->pairing.link == LP_LINK_CONNECTED ? MINT : view->color);
    ui.comparison_token = state->pairing.comparison_token;
    if (screen == LP_SCREEN_PAIRING && ui.comparison_token) {
        ui.qr_deadline = state->pairing.deadline_ms;
        uint32_t reply = ui.comparison_token << 1;
        label(12, 38, 216, 20, TEXT, LV_TEXT_ALIGN_CENTER, copy->compare);
        ui.line[0] = label(12, 66, 216, 44, AMBER, LV_TEXT_ALIGN_CENTER, "");
        ui.line[2] = label(12, 120, 216, 20, MUTED, LV_TEXT_ALIGN_CENTER, "");
        menu_button(152, 52, copy->no, 20, compare_click, (void *)(uintptr_t)reply);
        menu_button(212, 52, copy->yes, 20, compare_click, (void *)(uintptr_t)(reply | 1u));
        return;
    }
    label(12, screen == LP_SCREEN_PAIRING ? 34 : 43, 216, 24, TEXT, LV_TEXT_ALIGN_LEFT, view->heading);
    if (view->caption) label(12, 81, 216, 16, view->color, LV_TEXT_ALIGN_LEFT, view->caption);
    if (view->title) {
        box(12, 111, 216, 82, 9, SURFACE);
        label(24, 122, 192, 16, TEXT, LV_TEXT_ALIGN_LEFT, view->title);
        label(24, 147, 192, 14, MUTED, LV_TEXT_ALIGN_LEFT,
              view->body ? view->body : ui.version);
    }
    switch (screen) {
        case LP_SCREEN_PAIRING:
            ui.qr_deadline = state->pairing.deadline_ms;
            if (!qr_code(state->pairing.passkey, state->pairing.numeric)) {
                label(12, 72, 125, 16, MUTED, LV_TEXT_ALIGN_LEFT, copy->select_device);
            }
            if (state->pairing.numeric) {
                ui.line[2] = label(12, 201, 216, 16, MUTED, LV_TEXT_ALIGN_CENTER, "");
                break;
            }
            label(141, 68, 87, 14, MUTED, LV_TEXT_ALIGN_RIGHT, copy->passcode);
            ui.line[0] = label(147, 85, 81, 44, AMBER, LV_TEXT_ALIGN_RIGHT, "");
            ui.line[1] = label(147, 126, 81, 44, AMBER, LV_TEXT_ALIGN_RIGHT, "");
            ui.line[2] = label(147, 169, 81, 28, MUTED, LV_TEXT_ALIGN_RIGHT, "");
            const lv_font_t *code_font = font(44);
            lv_point_t zeroes, eights;
            lv_text_get_size(&zeroes, "000", code_font, -1, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            lv_text_get_size(&eights, "888", code_font, -1, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (zeroes.x > unit(81) || eights.x > unit(81)) code_font = font(36);
            for (size_t i = 0; i < 2; ++i) {
                lv_obj_set_style_text_letter_space(ui.line[i], -1, 0);
                lv_obj_set_style_text_font(ui.line[i], code_font, 0);
                lv_label_set_long_mode(ui.line[i], LV_LABEL_LONG_CLIP);
            }
            lv_label_set_long_mode(ui.line[2], LV_LABEL_LONG_CLIP);
            break;
        case LP_SCREEN_USB_OPEN:
            ui.line[0] = label(12, 210, 216, 24, MUTED, LV_TEXT_ALIGN_LEFT, "");
            break;
        case LP_SCREEN_CONNECTED:
        case LP_SCREEN_NO_DATA:
            box(12, 103, 216, 46, 9, SURFACE);
            box(12, 155, 216, 46, 9, SURFACE);
            label(24, 109, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, copy->reception);
            label(24, 161, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, copy->duration);
            ui.line[0] = label(24, 125, 192, 20, screen == LP_SCREEN_CONNECTED ? LIME : TEXT,
                               LV_TEXT_ALIGN_LEFT, "");
            ui.line[1] = label(24, 177, 192, 20, TEXT, LV_TEXT_ALIGN_LEFT, "");
            break;
        case LP_SCREEN_INFO:
            box(12, 80, 216, 114, 9, SURFACE);
            label(24, 91, 78, 14, MUTED, LV_TEXT_ALIGN_LEFT, copy->firmware);
            label(105, 91, 109, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.version);
            box(24, 117, 192, 1, 0, DIVIDER);
            label(24, 126, 60, 14, MUTED, LV_TEXT_ALIGN_LEFT, copy->board);
            label(88, 126, 126, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.board.board_name);
            box(24, 151, 192, 1, 0, DIVIDER);
            label(24, 161, 78, 14, MUTED, LV_TEXT_ALIGN_LEFT, copy->rx);
            ui.line[0] = label(104, 161, 110, 14, TEXT, LV_TEXT_ALIGN_RIGHT, "");
            break;
        case LP_SCREEN_RECEIVING:
            ui.line[0] = label(12, 109, 216, 44, TEXT, LV_TEXT_ALIGN_LEFT, "");
            box(12, 173, 216, 8, 4, DIVIDER);
            ui.progress = box(12, 173, 1, 8, 4, LIME);
            finish_notice();
            break;
        case LP_SCREEN_VERIFYING: finish_notice(); break;
        default: break;
    }
    bool touch = ui.board.touch;
    if (screen == LP_SCREEN_READY || screen == LP_SCREEN_EXPIRED || screen == LP_SCREEN_FAILED ||
        screen == LP_SCREEN_PAIRING) touch = touch && state->pairing.local_pairing;
    button(screen, touch);
}

static void set_line(size_t index, const char *value)
{
    if (ui.menu_open) return;
    lv_obj_t *label = ui.line[index];
    if (label && strcmp(value, lv_label_get_text(label)) != 0) lv_label_set_text(label, value);
}

static void brighten(void)
{
    if (!ui.dimmed && !ui.sleeping) return;
    ui.dimmed = false;
    ui.sleeping = false;
    if (ui.board.set_brightness) {
        const lp_settings_t settings = lp_settings_get();
        ui.board.set_brightness(settings.brightness);
    }
}

static void touch_read(lv_indev_t *input, lv_indev_data_t *data)
{
    ui.original_touch_read(input, data);
    if (data->state == LV_INDEV_STATE_PRESSED) {
        ui.last_touch_ms = now_ms();
        const lp_ui_state_t state = snapshot();
        if (state.ota == LP_OTA_RECEIVING || state.ota == LP_OTA_VERIFYING ||
            state.ota == LP_OTA_BOOTING) {
            ui.suppress_touch = true;
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        if (ui.dimmed || ui.sleeping) {
            brighten();
            ui.suppress_touch = true;
        }
        if (ui.suppress_touch) data->state = LV_INDEV_STATE_RELEASED;
    } else {
        ui.suppress_touch = false;
    }
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    const lp_ui_state_t state = snapshot();
    const uint32_t now = now_ms();
    lp_settings_t settings = lp_settings_get();
    if (settings.revision != observed_settings_revision) {
        const lp_language_t previous_language = observed_settings_language;
        observed_settings_revision = settings.revision;
        observed_settings_language = settings.language;
        if (ui.menu_page == MENU_LANGUAGE && settings.language != previous_language) {
            int index = lp_language_index(settings.language);
            ui.menu_language_index = index < 0 ? 0u : (unsigned)index;
        }
        ui.last_touch_ms = now;
        ui.dimmed = false;
        ui.sleeping = false;
        if (ui.board.set_brightness) ui.board.set_brightness(settings.brightness);
        ui.drawn = false;
    }
    lp_language_t next = lp_language_index(settings.language) >= 0 ? settings.language : LP_LANG_UNSET;
    atomic_store(&configured_language, next);
    if (language != next) {
        int index = lp_language_index(next);
        copy = &translations[index < 0 ? 0 : index];
        language = next;
        ui.drawn = false;
    }
    lp_ui_screen_t screen = lp_ui_screen(&state, ui.details, now);
    screen = lp_ui_first_run(screen, lp_ui_needs_language());
    if (ui.menu_open && ota_locks_menu(&state)) {
        ui.menu_open = false;
        ui.menu_command = MENU_COMMAND_NONE;
        ui.drawn = false;
    }
    if (!ui.drawn || screen != ui.active ||
        (screen == LP_SCREEN_PAIRING && (ui.qr_deadline != state.pairing.deadline_ms ||
                                        ui.comparison_token != state.pairing.comparison_token))) {
        ui.last_touch_ms = now;
        brighten();
        ui.drawn = true;
        ui.active = screen;
        draw(screen, &state);
    }
    bool idle_screen = ui.menu_open || screen == LP_SCREEN_CONNECTED || screen == LP_SCREEN_NO_DATA ||
                       screen == LP_SCREEN_READY || screen == LP_SCREEN_WAITING ||
                       screen == LP_SCREEN_INFO;
    if (idle_screen && state.ota == LP_OTA_IDLE && ui.board.touch && ui.board.set_brightness) {
        const uint32_t idle_ms = now - ui.last_touch_ms;
        if (settings.sleep && idle_ms >= (uint32_t)settings.sleep * 1000u && !ui.sleeping) {
            ui.board.set_brightness(0);
            ui.sleeping = true;
            ui.dimmed = false;
        } else if (settings.dim && idle_ms >= (uint32_t)settings.dim * 1000u &&
                   !ui.dimmed && !ui.sleeping) {
            uint8_t level = (uint8_t)(settings.brightness / 4u);
            if (level < 2) level = 2;
            ui.board.set_brightness(level);
            ui.dimmed = true;
        }
    }
    char value[32];
    switch (screen) {
        case LP_SCREEN_PAIRING: {
            if (state.pairing.comparison_token) {
                snprintf(value, sizeof(value), "%06" PRIu32, state.pairing.passkey);
                set_line(0, value);
            } else if (!state.pairing.numeric) {
                snprintf(value, sizeof(value), "%03" PRIu32, state.pairing.passkey / 1000u);
                set_line(0, value);
                snprintf(value, sizeof(value), "%03" PRIu32, state.pairing.passkey % 1000u);
                set_line(1, value);
            }
            uint32_t seconds = lp_ui_seconds_left(now, state.pairing.deadline_ms);
            snprintf(value, sizeof(value), "00:%02" PRIu32, seconds);
            set_line(2, value);
            break;
        }
        case LP_SCREEN_USB_OPEN:
            snprintf(value, sizeof(value), "00:%02" PRIu32,
                     lp_ui_seconds_left(now, state.pairing.deadline_ms));
            set_line(0, value);
            break;
        case LP_SCREEN_CONNECTED:
        case LP_SCREEN_NO_DATA: {
            if (state.packets_per_second) {
                snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                         state.packets_per_second > 999999 ? "/s" : copy->rate);
                set_line(0, value);
            } else set_line(0, copy->no_radio);
            const uint32_t elapsed = (now - state.connected_since_ms) / 1000u;
            snprintf(value, sizeof(value), "%02" PRIu32 ":%02" PRIu32 ":%02" PRIu32,
                     elapsed / 3600u, (elapsed / 60u) % 60u, elapsed % 60u);
            set_line(1, value);
            break;
        }
        case LP_SCREEN_INFO:
            snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                     state.packets_per_second > 9999 ? "/s" : copy->rate);
            set_line(0, value);
            break;
        case LP_SCREEN_RECEIVING:
            snprintf(value, sizeof(value), "%u %%", (unsigned)state.ota_percent);
            set_line(0, value);
            if (ui.progress) {
                lv_obj_set_width(ui.progress, unit(216 * state.ota_percent / 100));
                if (!state.ota_percent) lv_obj_add_flag(ui.progress, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_remove_flag(ui.progress, LV_OBJ_FLAG_HIDDEN);
            }
            break;
        default: break;
    }
    if (ui.menu_open) {
        if (ui.menu_page == MENU_OVERVIEW) {
            set_menu_line(0, link_status(&state));
            if (state.packets_per_second) {
                snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                         state.packets_per_second > 999999 ? "/s" : copy->rate);
            } else {
                snprintf(value, sizeof(value), "%s", copy->no_radio);
            }
            set_menu_line(1, value);
            const uint32_t elapsed = (now - state.connected_since_ms) / 1000u;
            snprintf(value, sizeof(value), "%02" PRIu32 ":%02" PRIu32 ":%02" PRIu32,
                     elapsed / 3600u, (elapsed / 60u) % 60u, elapsed % 60u);
            set_menu_line(2, state.pairing.link == LP_LINK_CONNECTED ? value : "--:--:--");
        } else if (ui.menu_page == MENU_RADIO) {
            if (state.packets_per_second) {
                snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                         state.packets_per_second > 999999 ? "/s" : copy->rate);
            } else {
                snprintf(value, sizeof(value), "%s", copy->no_radio);
            }
            set_menu_line(0, value);
            uint32_t counts[6] = {0};
            lp_settings_counts(counts);
            for (unsigned i = 0; i < 6; ++i) {
                snprintf(value, sizeof(value), "%" PRIu32, counts[i]);
                set_menu_line(i + 1, value);
            }
        } else if (ui.menu_page == MENU_BLUETOOTH) {
            set_menu_line(0, link_status(&state));
        } else if (ui.menu_page == MENU_FIRMWARE) {
            set_menu_line(0, ota_status(state.ota));
            set_menu_line(1, ui.version);
        }
    }
}

void lp_ui_start(void)
{
    if (lp_ui_board_init(&ui.board) != ESP_OK || !lvgl_port_lock(1000)) {
        esp_rom_printf("Lanephase: display unavailable; receiver will start without UI.\n");
        return;
    }
    load_language();
    int w = lv_display_get_horizontal_resolution(ui.board.display);
    int h = lv_display_get_vertical_resolution(ui.board.display);
    unsigned sx = (unsigned)(w * 1000 / WIDTH), sy = (unsigned)(h * 1000 / HEIGHT);
    ui.scale = sx < sy ? sx : sy;
    ui.x_offset = (w - unit(WIDTH)) / 2;
    ui.y_offset = (h - unit(HEIGHT)) / 2;
    ui.screen = lv_display_get_screen_active(ui.board.display);
    lv_obj_remove_style_all(ui.screen);
    lv_obj_remove_flag(ui.screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(ui.screen, lv_color_hex(INK), 0);
    lv_obj_set_style_bg_opa(ui.screen, LV_OPA_COVER, 0);
    ui.logo = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                    .w = 144, .h = 92, .stride = 288 },
        .data_size = 144 * 92 * 2,
        .data = logo_pixels,
    };
    if (!lp_ble_short_id(ui.device)) strcpy(ui.device, "Lanephase");
    snprintf(ui.version, sizeof(ui.version), "v%.24s", esp_app_get_description()->version);
    char *suffix = strchr(ui.version, '@');
    if (suffix) *suffix = '\0';
    if (lv_timer_create(refresh, 200, NULL)) {
        if (ui.board.touch && ui.board.set_brightness) {
            ui.original_touch_read = lv_indev_get_read_cb(ui.board.touch);
            lv_indev_set_read_cb(ui.board.touch, touch_read);
        }
        atomic_store(&display_ready, true);
        atomic_store(&touch_ready, ui.board.touch != NULL);
        refresh(NULL);
        if (ui.board.set_brightness) ui.board.set_brightness(lp_settings_get().brightness);
    }
    lvgl_port_unlock();
}
