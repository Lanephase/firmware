#include "ui.h"
#include "display.h"
#include "cits_ble.h"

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
static const char *OTA_NAMESPACE = "cits-ui";
static const char *OTA_CANDIDATE = "ota-slot";
static const char PAIR_URL[] = "lanephase://";
extern const uint8_t logo_pixels[] asm("_binary_lanephase_mark_rgb565_start");

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static cits_ui_state_t live;
static _Atomic bool display_ready;
static _Atomic bool touch_ready;
static _Atomic cits_language_t requested_language;
static cits_language_t language, persisted_language;
#define TR(de, en) (language == CITS_LANG_DE ? (de) : (en))

bool cits_ui_needs_language(void)
{
    return cits_ui_has_touch() && atomic_load(&requested_language) == CITS_LANG_UNSET;
}

void cits_ui_set_language(cits_language_t value)
{
    if (value == CITS_LANG_DE || value == CITS_LANG_EN) atomic_store(&requested_language, value);
}

// LVGL owns flash access for the preference. Never block the NimBLE host.
static void load_language(void)
{
    nvs_handle_t nvs;
    uint8_t value = 0;
    if (nvs_open(OTA_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_u8(nvs, "language", &value) == ESP_OK &&
            (value == CITS_LANG_DE || value == CITS_LANG_EN)) persisted_language = value;
        nvs_close(nvs);
    }
    atomic_store(&requested_language, persisted_language);
}

static void save_language(void)
{
    if (!language || language == persisted_language) return;
    nvs_handle_t nvs;
    if (nvs_open(OTA_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (nvs_set_u8(nvs, "language", language) == ESP_OK && nvs_commit(nvs) == ESP_OK)
        persisted_language = language;
    nvs_close(nvs);
}
/* All LVGL objects and navigation are owned by the LVGL task. */
static struct {
    cits_ui_display_t board;
    lv_obj_t *screen, *line[3], *progress;
    lv_draw_buf_t *qr_buffer;
    lv_image_dsc_t logo;
    bool details, drawn, dimmed, suppress_touch;
    uint32_t last_touch_ms;
    lv_indev_read_cb_t original_touch_read;
    cits_ui_screen_t active;
    unsigned scale;
    int x_offset, y_offset;
    char device[12], version[32];
} ui;

struct view {
    const char *heading, *caption, *title, *body;
    uint32_t color;
};

static const struct view english[CITS_SCREEN_LANGUAGE + 1] = {
    [CITS_SCREEN_READY] = { "Ready to pair", NULL, "Open Lanephase", "Start pairing on the\nreceiver.", AMBER },
    [CITS_SCREEN_WAITING] = { "Waiting for\nLanephase", NULL, "Pairing saved", "Reconnects automatically.", MUTED },
    [CITS_SCREEN_PAIRING] = { "Pair receiver", NULL, NULL, NULL, AMBER },
    [CITS_SCREEN_SECURING] = { "Securing link", NULL, "Bluetooth LE", "Checking connection", AMBER },
    [CITS_SCREEN_CONNECTED] = { "Connected", "Bluetooth LE · encrypted", NULL, NULL, MINT },
    [CITS_SCREEN_NO_DATA] = { "Connected", "Bluetooth LE · encrypted", NULL, NULL, MINT },
    [CITS_SCREEN_EXPIRED] = { "Pairing expired", NULL, "Code expired", "Pair again for a new code.", AMBER },
    [CITS_SCREEN_FAILED] = { "Pairing failed", NULL, "Try again", "Add the receiver again\nin Lanephase.", RED },
    [CITS_SCREEN_USB_REQUIRED] = { "Enable pairing", NULL, "USB required", "Enable pairing over USB.", AMBER },
    [CITS_SCREEN_USB_OPEN] = { "Pairing enabled", NULL, "USB approval active", "Select the receiver\nin Lanephase.", AMBER },
    [CITS_SCREEN_ERROR] = { "Receiver error", NULL, "Startup failed", "Open USB diagnostics.", RED },
    [CITS_SCREEN_INFO] = { "Device info", NULL, NULL, NULL, MUTED },
    [CITS_SCREEN_RECEIVING] = { "Update", "Transferring firmware", NULL, NULL, MUTED },
    [CITS_SCREEN_VERIFYING] = { "Verifying\nsignature", NULL, "Transfer complete", "Checking signature", MUTED },
    [CITS_SCREEN_STAGED] = { "Update ready", NULL, "Signature verified", "Restart to apply.", MINT },
    [CITS_SCREEN_BOOTING] = { "Restarting", NULL, "Signature verified", "Loading new firmware.", MUTED },
    [CITS_SCREEN_REJECTED] = { "Update rejected", NULL, "Invalid firmware", "Previous version active.", RED },
    [CITS_SCREEN_INTERRUPTED] = { "Update stopped", NULL, "Transfer interrupted", "Retry in Lanephase.", MUTED },
    [CITS_SCREEN_ROLLBACK] = { "Update reverted", NULL, "Previous version", NULL, RED },
};

static const struct view german[CITS_SCREEN_LANGUAGE + 1] = {
    [CITS_SCREEN_READY] = { "Bereit zum\nKoppeln", NULL, "Lanephase öffnen", "Am Empfänger\nKopplung starten.", AMBER },
    [CITS_SCREEN_WAITING] = { "Warte auf\nLanephase", NULL, "Kopplung gespeichert", "Automatischer\nVerbindungsaufbau.", MUTED },
    [CITS_SCREEN_PAIRING] = { "Gerät koppeln", NULL, NULL, NULL, AMBER },
    [CITS_SCREEN_SECURING] = { "Verbindung\nwird geprüft", NULL, "Bluetooth LE", "Sicherung läuft", AMBER },
    [CITS_SCREEN_CONNECTED] = { "Verbunden", "BLE · verschlüsselt", NULL, NULL, MINT },
    [CITS_SCREEN_NO_DATA] = { "Verbunden", "BLE · verschlüsselt", NULL, NULL, MINT },
    [CITS_SCREEN_EXPIRED] = { "Kopplung\nabgelaufen", NULL, "Code abgelaufen", "Für einen neuen Code\nerneut koppeln.", AMBER },
    [CITS_SCREEN_FAILED] = { "Kopplung\nfehlgeschlagen", NULL, "Neuer Versuch", "Gerät in Lanephase\nerneut hinzufügen.", RED },
    [CITS_SCREEN_USB_REQUIRED] = { "Kopplung\nfreigeben", NULL, "USB benötigt", "Empfänger per USB\nzur Kopplung freigeben.", AMBER },
    [CITS_SCREEN_USB_OPEN] = { "Kopplung\nfreigegeben", NULL, "USB-Freigabe aktiv", "Empfänger in Lanephase\nauswählen.", AMBER },
    [CITS_SCREEN_ERROR] = { "Empfängerfehler", NULL, "Start fehlgeschlagen", "USB-Diagnose öffnen.", RED },
    [CITS_SCREEN_INFO] = { "Geräteinfo", NULL, NULL, NULL, MUTED },
    [CITS_SCREEN_RECEIVING] = { "Update", "Wird übertragen", NULL, NULL, MUTED },
    [CITS_SCREEN_VERIFYING] = { "Signatur\nwird geprüft", NULL, "Übertragung fertig", "Signaturprüfung läuft", MUTED },
    [CITS_SCREEN_STAGED] = { "Update bereit", NULL, "Signatur geprüft", "Zum Übernehmen\nneu starten.", MINT },
    [CITS_SCREEN_BOOTING] = { "Startet neu", NULL, "Signatur geprüft", "Lade neue Firmware.", MUTED },
    [CITS_SCREEN_REJECTED] = { "Update\nabgelehnt", NULL, "Firmware ungültig", "Bisherige Version aktiv.", RED },
    [CITS_SCREEN_INTERRUPTED] = { "Update\nabgebrochen", NULL, "Übertragung beendet", "Erneut über Lanephase.", MUTED },
    [CITS_SCREEN_ROLLBACK] = { "Update\nzurückgesetzt", NULL, "Vorige Version aktiv", NULL, RED },
};

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static cits_ui_state_t snapshot(void)
{
    portENTER_CRITICAL(&state_lock);
    cits_ui_state_t result = live;
    portEXIT_CRITICAL(&state_lock);
    return result;
}

bool cits_ui_has_display(void) { return atomic_load(&display_ready); }
bool cits_ui_has_touch(void) { return atomic_load(&touch_ready); }

void cits_ui_pairing_changed(cits_ui_pairing_t state)
{
    if (!cits_ui_has_display()) return;
    uint32_t now = now_ms();
    portENTER_CRITICAL(&state_lock);
    if (state.link == CITS_LINK_CONNECTED && live.pairing.link != CITS_LINK_CONNECTED) {
        live.connected_since_ms = now;
    }
    live.pairing = state;
    portEXIT_CRITICAL(&state_lock);
}

void cits_ui_packets(uint32_t pps)
{
    if (!cits_ui_has_display()) return;
    portENTER_CRITICAL(&state_lock);
    live.packets_per_second = pps;
    portEXIT_CRITICAL(&state_lock);
}

void cits_ui_update(cits_ui_ota_t state, uint32_t received, uint32_t total)
{
    if (!cits_ui_has_display()) return;
    uint8_t percent = cits_ui_progress(received, total);
    portENTER_CRITICAL(&state_lock);
    live.ota = state;
    live.ota_percent = percent;
    portEXIT_CRITICAL(&state_lock);
}

void cits_ui_track_ota(uint8_t subtype)
{
    if (!cits_ui_has_display()) return;
    nvs_handle_t nvs;
    if (nvs_open(OTA_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (nvs_set_u8(nvs, OTA_CANDIDATE, subtype) == ESP_OK) (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static void clear_candidate(void)
{
    nvs_handle_t nvs;
    if (nvs_open(OTA_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (nvs_erase_key(nvs, OTA_CANDIDATE) == ESP_OK) (void)nvs_commit(nvs);
    nvs_close(nvs);
}

void cits_ui_check_ota(void)
{
    if (!cits_ui_has_display()) return;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        cits_ui_update(CITS_OTA_BOOTING, 0, 0);
        return;
    }
    nvs_handle_t nvs;
    if (nvs_open(OTA_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;
    uint8_t subtype;
    esp_err_t found = nvs_get_u8(nvs, OTA_CANDIDATE, &subtype);
    nvs_close(nvs);
    if (found != ESP_OK) return;
    const esp_partition_t *candidate = esp_partition_find_first(ESP_PARTITION_TYPE_APP, subtype, NULL);
    if (candidate && candidate->address != running->address &&
        esp_ota_get_state_partition(candidate, &state) == ESP_OK &&
        (state == ESP_OTA_IMG_ABORTED || state == ESP_OTA_IMG_INVALID)) {
        cits_ui_update(CITS_OTA_ROLLBACK, 0, 0);
    }
    clear_candidate();
}

void cits_ui_confirm_ota(void)
{
    if (!cits_ui_has_display()) return;
    clear_candidate();
    cits_ui_update(CITS_OTA_IDLE, 0, 0);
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

static void header(uint32_t color)
{
    logo(11, 6, 23);
    label(39, 8, 102, 14, TEXT, LV_TEXT_ALIGN_LEFT, "Lanephase");
    label(144, 9, 63, 12, MUTED, LV_TEXT_ALIGN_RIGHT, ui.device);
    box(216, 10, 12, 12, 6, color);
    box(12, 27, 216, 1, 0, DIVIDER);
}

static void click(lv_event_t *event)
{
    cits_ui_action_t action = (cits_ui_action_t)(uintptr_t)lv_event_get_user_data(event);
    cits_ui_state_t state = snapshot();
    if (action != cits_ui_action(cits_ui_screen(&state, ui.details, now_ms()), ui.board.touch)) return;
    switch (action) {
        case CITS_ACTION_INFO:
            ui.details = true;
            if (state.ota >= CITS_OTA_REJECTED) cits_ui_update(CITS_OTA_IDLE, 0, 0);
            break;
        case CITS_ACTION_BACK: ui.details = false; break;
        case CITS_ACTION_PAIR: cits_ble_touch_enrollment(true); break;
        case CITS_ACTION_CANCEL_PAIR: cits_ble_touch_enrollment(false); break;
        case CITS_ACTION_RESTART: if (state.ota == CITS_OTA_STAGED) esp_restart(); break;
        case CITS_ACTION_NONE: break;
    }
}

static void button(cits_ui_screen_t screen, bool touch)
{
    static const char *const actions_en[] = {
        [CITS_ACTION_INFO] = "Device info", [CITS_ACTION_BACK] = "Back",
        [CITS_ACTION_PAIR] = "Pair again", [CITS_ACTION_CANCEL_PAIR] = "Cancel",
        [CITS_ACTION_RESTART] = "Restart",
    };
    static const char *const titles[] = {
        [CITS_ACTION_INFO] = "Geräteinfo", [CITS_ACTION_BACK] = "Zurück",
        [CITS_ACTION_PAIR] = "Erneut koppeln", [CITS_ACTION_CANCEL_PAIR] = "Abbrechen",
        [CITS_ACTION_RESTART] = "Neu starten",
    };
    cits_ui_action_t action = cits_ui_action(screen, touch);
    if (!action) return;
    bool pairing = screen == CITS_SCREEN_PAIRING;
    int y = pairing ? 214 : 208;
    lv_obj_t *target = box(12, y, 216, 64, 10, pairing ? INK : SURFACE);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(target, click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_set_style_bg_color(target, lv_color_hex(DIVIDER), LV_STATE_PRESSED);
    if (pairing) box(12, 222, 216, 48, 10, SURFACE);
    const char *title = screen == CITS_SCREEN_READY ? TR("Koppeln", "Pair") : TR(titles[action], actions_en[action]);
    label(12, pairing ? 236 : 229, 216, 20, TEXT, LV_TEXT_ALIGN_CENTER, title);
}

/* Rasterize the URI to integer modules with four quiet modules on all sides. */
static bool qr_code(void)
{
    enum { BUFFER = qrcodegen_BUFFER_LEN_FOR_VERSION(QR_VERSION) };
    uint8_t data[BUFFER], scratch[BUFFER];
    if (!qrcodegen_encodeText(PAIR_URL, scratch, data, qrcodegen_Ecc_HIGH, QR_VERSION,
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
    lv_obj_set_pos(qr, ui.x_offset + unit(12) - QR_MARGIN * module, ui.y_offset + unit(60));
    return true;
}

static void finish_notice(void)
{
    box(12, 216, 216, 1, 0, DIVIDER);
    label(12, 229, 216, 16, TEXT, LV_TEXT_ALIGN_LEFT, TR("Nicht ausschalten", "Keep receiver on"));
}

static void choose_language(lv_event_t *event)
{
    if (!cits_ui_needs_language()) return;
    cits_ui_set_language((cits_language_t)(uintptr_t)lv_event_get_user_data(event));
#if CONFIG_CITS_AUTO_PAIR_UNOWNED
    if (snapshot().pairing.link == CITS_LINK_READY) cits_ble_touch_enrollment(true);
#endif
}

static void language_button(int y, cits_language_t value, const char *name)
{
    lv_obj_t *target = box(12, y, 216, 60, 10, SURFACE);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(target, choose_language, LV_EVENT_CLICKED, (void *)(uintptr_t)value);
    lv_obj_set_style_bg_color(target, lv_color_hex(DIVIDER), LV_STATE_PRESSED);
    label(12, y + 18, 216, 20, TEXT, LV_TEXT_ALIGN_CENTER, name);
}

static void draw(cits_ui_screen_t screen, const cits_ui_state_t *state)
{
    lv_obj_clean(ui.screen);
    if (ui.qr_buffer) lv_draw_buf_destroy(ui.qr_buffer);
    ui.qr_buffer = NULL;
    memset(ui.line, 0, sizeof(ui.line));
    ui.progress = NULL;
    const struct view *view = TR(&german[screen], &english[screen]);
    if (screen == CITS_SCREEN_LANGUAGE) {
        header(LIME);
        label(12, 42, 216, 24, TEXT, LV_TEXT_ALIGN_LEFT, "Language");
        label(12, 73, 216, 20, MUTED, LV_TEXT_ALIGN_LEFT, "Sprache");
        language_button(115, CITS_LANG_EN, "English");
        language_button(187, CITS_LANG_DE, "Deutsch");
        return;
    }
    if (screen == CITS_SCREEN_BOOT) {
        logo(48, 70, 144);
        label(12, 160, 216, 36, TEXT, LV_TEXT_ALIGN_CENTER, "Lanephase");
        label(12, 201, 216, 16, MUTED, LV_TEXT_ALIGN_CENTER, TR("Empfänger startet", "Starting receiver"));
        return;
    }
    header(screen == CITS_SCREEN_INFO && state->pairing.link == CITS_LINK_CONNECTED ? MINT : view->color);
    label(12, screen == CITS_SCREEN_PAIRING ? 34 : 43, 216, 24, TEXT, LV_TEXT_ALIGN_LEFT, view->heading);
    if (view->caption) label(12, 81, 216, 16, view->color, LV_TEXT_ALIGN_LEFT, view->caption);
    if (view->title) {
        box(12, 111, 216, 82, 9, SURFACE);
        label(24, 122, 192, 16, TEXT, LV_TEXT_ALIGN_LEFT, view->title);
        label(24, 147, 192, 14, MUTED, LV_TEXT_ALIGN_LEFT,
              view->body ? view->body : ui.version);
    }
    switch (screen) {
        case CITS_SCREEN_PAIRING:
            if (!qr_code()) {
                label(12, 72, 125, 16, MUTED, LV_TEXT_ALIGN_LEFT, TR("In Lanephase\nauswählen.", "Select in\nLanephase."));
            }
            label(141, 68, 87, 14, MUTED, LV_TEXT_ALIGN_RIGHT, TR("Einmalcode", "Passcode"));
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
        case CITS_SCREEN_USB_OPEN:
            ui.line[0] = label(12, 210, 216, 24, MUTED, LV_TEXT_ALIGN_LEFT, "");
            break;
        case CITS_SCREEN_CONNECTED:
        case CITS_SCREEN_NO_DATA:
            box(12, 103, 216, 46, 9, SURFACE);
            box(12, 155, 216, 46, 9, SURFACE);
            label(24, 109, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, TR("C-ITS-Empfang", "C-ITS reception"));
            label(24, 161, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, TR("Verbindungsdauer", "Connected for"));
            ui.line[0] = label(24, 125, 192, 20, screen == CITS_SCREEN_CONNECTED ? LIME : TEXT,
                               LV_TEXT_ALIGN_LEFT, "");
            ui.line[1] = label(24, 177, 192, 20, TEXT, LV_TEXT_ALIGN_LEFT, "");
            break;
        case CITS_SCREEN_INFO:
            box(12, 80, 216, 114, 9, SURFACE);
            label(24, 91, 78, 14, MUTED, LV_TEXT_ALIGN_LEFT, "Firmware");
            label(105, 91, 109, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.version);
            box(24, 117, 192, 1, 0, DIVIDER);
            label(24, 126, 60, 14, MUTED, LV_TEXT_ALIGN_LEFT, "Board");
            label(88, 126, 126, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.board.board_name);
            box(24, 151, 192, 1, 0, DIVIDER);
            label(24, 161, 78, 14, MUTED, LV_TEXT_ALIGN_LEFT, TR("Empfang", "Reception"));
            ui.line[0] = label(104, 161, 110, 14, TEXT, LV_TEXT_ALIGN_RIGHT, "");
            break;
        case CITS_SCREEN_RECEIVING:
            ui.line[0] = label(12, 109, 216, 44, TEXT, LV_TEXT_ALIGN_LEFT, "");
            box(12, 173, 216, 8, 4, DIVIDER);
            ui.progress = box(12, 173, 1, 8, 4, LIME);
            finish_notice();
            break;
        case CITS_SCREEN_VERIFYING: finish_notice(); break;
        default: break;
    }
    bool touch = ui.board.touch;
    if (screen == CITS_SCREEN_READY || screen == CITS_SCREEN_EXPIRED || screen == CITS_SCREEN_FAILED ||
        screen == CITS_SCREEN_PAIRING) touch = touch && state->pairing.local_pairing;
    button(screen, touch);
}

static void set_line(size_t index, const char *value)
{
    lv_obj_t *label = ui.line[index];
    if (label && strcmp(value, lv_label_get_text(label)) != 0) lv_label_set_text(label, value);
}

static void brighten(void)
{
    if (!ui.dimmed) return;
    ui.dimmed = false;
    ui.board.set_brightness(100);
}

static void touch_read(lv_indev_t *input, lv_indev_data_t *data)
{
    ui.original_touch_read(input, data);
    if (data->state == LV_INDEV_STATE_PRESSED) {
        ui.last_touch_ms = now_ms();
        if (ui.dimmed) {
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
    const cits_ui_state_t state = snapshot();
    const uint32_t now = now_ms();
    cits_language_t next = atomic_load(&requested_language);
    if (language != next) {
        language = next;
        ui.drawn = false;
        save_language();
    }
    cits_ui_screen_t screen = cits_ui_screen(&state, ui.details, now);
    screen = cits_ui_first_run(screen, cits_ui_needs_language());
    if (!ui.drawn || screen != ui.active) {
        ui.last_touch_ms = now;
        brighten();
        ui.drawn = true;
        ui.active = screen;
        draw(screen, &state);
    }
    bool idle_screen = screen == CITS_SCREEN_CONNECTED || screen == CITS_SCREEN_NO_DATA ||
                       screen == CITS_SCREEN_READY || screen == CITS_SCREEN_WAITING ||
                       screen == CITS_SCREEN_INFO;
    if (idle_screen && ui.board.touch && ui.board.set_brightness && !ui.dimmed &&
        now - ui.last_touch_ms >= 30000u) {
        ui.board.set_brightness(25);
        ui.dimmed = true;
    }
    char value[32];
    switch (screen) {
        case CITS_SCREEN_PAIRING: {
            snprintf(value, sizeof(value), "%03" PRIu32, state.pairing.passkey / 1000u);
            set_line(0, value);
            snprintf(value, sizeof(value), "%03" PRIu32, state.pairing.passkey % 1000u);
            set_line(1, value);
            uint32_t seconds = cits_ui_seconds_left(now, state.pairing.deadline_ms);
            snprintf(value, sizeof(value), "00:%02" PRIu32, seconds);
            set_line(2, value);
            break;
        }
        case CITS_SCREEN_USB_OPEN:
            snprintf(value, sizeof(value), "00:%02" PRIu32,
                     cits_ui_seconds_left(now, state.pairing.deadline_ms));
            set_line(0, value);
            break;
        case CITS_SCREEN_CONNECTED:
        case CITS_SCREEN_NO_DATA: {
            if (state.packets_per_second) {
                snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                         state.packets_per_second > 999999 ? "/s" : TR("Pakete/s", "pkts/s"));
                set_line(0, value);
            } else set_line(0, TR("Keine Funkdaten", "No radio data"));
            const uint32_t elapsed = (now - state.connected_since_ms) / 1000u;
            snprintf(value, sizeof(value), "%02" PRIu32 ":%02" PRIu32 ":%02" PRIu32,
                     elapsed / 3600u, (elapsed / 60u) % 60u, elapsed % 60u);
            set_line(1, value);
            break;
        }
        case CITS_SCREEN_INFO:
            snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                     state.packets_per_second > 9999 ? "/s" : TR("Pakete/s", "pkts/s"));
            set_line(0, value);
            break;
        case CITS_SCREEN_RECEIVING:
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
}

void cits_ui_start(void)
{
    if (cits_ui_board_init(&ui.board) != ESP_OK || !lvgl_port_lock(1000)) {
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
    if (!cits_ble_short_id(ui.device)) strcpy(ui.device, "Lanephase");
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
        if (ui.board.set_brightness) ui.board.set_brightness(100);
    }
    lvgl_port_unlock();
}
