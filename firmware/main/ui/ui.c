#include "ui_internal.h"
#include "status_light.h"
#include "lp_ble.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
extern const uint8_t logo_pixels[] asm("_binary_lanephase_mark_rgb565_start");

struct ui_context ui;
static uint32_t observed_settings_revision;
static lp_language_t observed_settings_language;

#include "translations.inc"
const struct translation *const ui_translations = translations;
const size_t ui_translation_count = sizeof(translations) / sizeof(translations[0]);
const char *const ui_language_names = language_names;

// Mark the stored settings as seen. refresh() then reacts only to changes
// from another writer (the BLE settings characteristic), not to our own.
static lp_settings_t observe_settings(void)
{
    const lp_settings_t latest = lp_settings_get();
    observed_settings_revision = latest.revision;
    observed_settings_language = latest.language;
    return latest;
}

// Store a change made on the device itself.
bool ui_store_settings(lp_settings_t settings)
{
    if (!lp_settings_set(settings)) return false;
    observe_settings();
    return true;
}

static void load_language(void)
{
    const lp_settings_t settings = observe_settings();
    atomic_store(&ui_configured_language,
                 lp_language_index(settings.language) >= 0 ? settings.language : LP_LANG_UNSET);
}

static void menu_header_click(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = ui_snapshot();
    if (!ui.board.touch || lp_ui_needs_language() || ui_ota_locks_menu(&state)) return;
    ui.menu_open = !ui.menu_open;
    ui.menu_page = MENU_INDEX;
    ui.menu_command = MENU_COMMAND_NONE;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void header(uint32_t color)
{
    const int pad = ui.board.corner_inset;
    ui_logo(11 + pad, 9, pad ? 18 : 21);
    ui_label(37 + pad - (pad ? 4 : 0), pad ? 10 : 9, 80 - pad, pad ? 12 : 14, TEXT, LV_TEXT_ALIGN_LEFT, "Lanephase");
    ui_label(125 - pad, 10, 56, 12, MUTED, LV_TEXT_ALIGN_RIGHT, ui.device);
    ui_box(187 - pad, 11, 12, 12, 6, color);
    ui_box(12, 28, 216, 1, 0, DIVIDER);
    const lp_ui_state_t state = ui_snapshot();
    if (!ui.board.touch || lp_ui_needs_language() || ui_ota_locks_menu(&state)) return;
    lv_obj_t *target = ui_box(203 - pad, 3, 34 + pad, 25, 4, INK);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(SURFACE), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, menu_header_click, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < 3; ++i) ui_box(213 - pad, 10 + i * 6, 14, 2, 1, color);
}

static void perform_action(lp_ui_action_t action)
{
    lp_ui_state_t state = ui_snapshot();
    if (action != lp_ui_action(lp_ui_screen(&state, ui.details, ui_now_ms()), lp_ui_has_input())) return;
    switch (action) {
        case LP_ACTION_INFO:
            ui.details = true;
            if (state.ota >= LP_OTA_REJECTED) lp_ui_update(LP_OTA_IDLE, 0, 0);
            break;
        case LP_ACTION_BACK: ui.details = false; break;
        case LP_ACTION_PAIR: lp_ble_local_enrollment(true); break;
        case LP_ACTION_CANCEL_PAIR: lp_ble_local_enrollment(false); break;
        case LP_ACTION_RESTART: if (state.ota == LP_OTA_STAGED) esp_restart(); break;
        case LP_ACTION_NONE: break;
    }
}

static void click(lv_event_t *event)
{
    perform_action((lp_ui_action_t)(uintptr_t)lv_event_get_user_data(event));
}

static void button(lp_ui_screen_t screen, bool touch)
{
    lp_ui_action_t action = lp_ui_action(screen, touch);
    if (!action) return;
    bool pairing = screen == LP_SCREEN_PAIRING;
    int pad = ui.board.corner_inset / 2;
    int y = pairing ? 220 : 208;
    lv_obj_t *target = ui_box(12 + pad, y, 216 - 2 * pad, 60 - pad, 12, pairing ? INK : SURFACE);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(target, click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_set_style_bg_color(target, lv_color_hex(DIVIDER), LV_STATE_PRESSED);
    if (pairing) ui_box(12 + pad, 222, 216 - 2 * pad, 46, 12, SURFACE);
    const char *title = screen == LP_SCREEN_READY ? ui.copy->pair : ui.copy->actions[action];
    ui_label(12, pairing ? 233 : 227, 216, 20, TEXT, LV_TEXT_ALIGN_CENTER, title);
}

static void finish_notice(void)
{
    ui_box(12, 216, 216, 1, 0, DIVIDER);
    ui_label(12, 229, 216, 16, TEXT, LV_TEXT_ALIGN_LEFT, ui.copy->keep_on);
}

static void commit_language(lv_obj_t *roller)
{
    if (!lp_ui_needs_language()) return;
    lp_language_t id = lp_language_at(lv_roller_get_selected(roller));
    if (!id) return;
    lp_settings_t settings = lp_settings_get();
    settings.language = id;
    if (!ui_store_settings(settings)) return;
    atomic_store(&ui_configured_language, id);
#if CONFIG_LP_AUTO_PAIR_UNOWNED
    if (ui_snapshot().pairing.link == LP_LINK_READY) lp_ble_local_enrollment(true);
#endif
}

static void choose_language(lv_event_t *event)
{
    commit_language(lv_event_get_user_data(event));
}

static void preview_language(lv_event_t *event)
{
    unsigned index = lv_roller_get_selected(lv_event_get_target(event));
    if (index < ui_translation_count)
        lv_label_set_text(lv_event_get_user_data(event), ui_translations[index].prompt);
}

void ui_draw_languages(void)
{
    int width = ui.compact ? 148 : 216;
    lv_obj_t *prompt = ui_label(12, 40, width, ui.compact ? 20 : 24, TEXT, LV_TEXT_ALIGN_LEFT, ui_translations[0].prompt);
    lv_obj_t *roller = lv_roller_create(ui.screen);
    lv_obj_remove_style_all(roller);
    ui_place(roller, 12, ui.compact ? 90 : 76);
    lv_obj_set_width(roller, ui_unit(width));
    lv_obj_set_style_text_font(roller, ui_font(20), 0);
    lv_obj_set_style_text_align(roller, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(roller, ui_unit(18), 0);
    lv_obj_set_style_text_color(roller, lv_color_hex(MUTED), 0);
    lv_obj_set_style_bg_color(roller, lv_color_hex(SURFACE), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_radius(roller, ui_unit(10), LV_PART_SELECTED);
    lv_obj_set_style_text_color(roller, lv_color_hex(LIME), LV_PART_SELECTED);
    lv_obj_set_style_anim_duration(roller, 150, 0);
    lv_roller_set_options(roller, ui_language_names, LV_ROLLER_MODE_INFINITE);
    lv_roller_set_visible_row_count(roller, 3);
    lv_obj_add_event_cb(roller, preview_language, LV_EVENT_VALUE_CHANGED, prompt);
    if (ui.compact) {
        ui.roller = roller;
        ui.language_prompt = prompt;
        ui_key_hint(235, "BOOT", ">", TEXT);
        ui_key_hint(272, "BOOT 1 s", "OK", LIME);
        return;
    }

    int pad = ui.board.corner_inset / 2;
    lv_obj_t *confirm = ui_box(12 + pad, 212, 216 - 2 * pad, 54, 12, LIME);
    lv_obj_add_flag(confirm, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(confirm, lv_color_hex(MINT), LV_STATE_PRESSED);
    lv_obj_add_event_cb(confirm, choose_language, LV_EVENT_CLICKED, roller);
    ui_label(12, 228, 216, 20, INK, LV_TEXT_ALIGN_CENTER, "OK");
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
        if (ui.compact) ui_key_menu_draw();
        else ui_draw_menu(state);
        return;
    }
    const struct view *view = &ui.copy->views[screen];
    if (ui.compact) {
        ui_compact_screen(screen, state, view);
        return;
    }
    if (screen == LP_SCREEN_LANGUAGE) {
        header(LIME);
        ui_draw_languages();
        return;
    }
    if (screen == LP_SCREEN_BOOT) {
        ui_logo(48, 70, 144);
        ui_label(12, 160, 216, 36, TEXT, LV_TEXT_ALIGN_CENTER, "Lanephase");
        ui_label(12, 201, 216, 16, MUTED, LV_TEXT_ALIGN_CENTER, ui.copy->boot);
        return;
    }
    header(screen == LP_SCREEN_INFO && state->pairing.link == LP_LINK_CONNECTED ? MINT : view->color);
    ui.comparison_token = state->pairing.comparison_token;
    if (screen == LP_SCREEN_PAIRING && ui.comparison_token) {
        ui.qr_deadline = state->pairing.deadline_ms;
        uint32_t reply = ui.comparison_token << 1;
        ui_label(12, 38, 216, 20, TEXT, LV_TEXT_ALIGN_CENTER, ui.copy->compare);
        ui.line[0] = ui_label(12, 66, 216, 44, AMBER, LV_TEXT_ALIGN_CENTER, "");
        ui.line[2] = ui_label(12, 120, 216, 20, MUTED, LV_TEXT_ALIGN_CENTER, "");
        ui_menu_button(152, 52, ui.copy->no, 20, compare_click, (void *)(uintptr_t)reply);
        ui_menu_button(212, 52, ui.copy->yes, 20, compare_click, (void *)(uintptr_t)(reply | 1u));
        return;
    }
    // The opaque QR code starts at 55, right below this one-line heading.
    if (screen == LP_SCREEN_PAIRING) ui_label(12, 31, 216, 20, TEXT, LV_TEXT_ALIGN_LEFT, view->heading);
    else ui_label(12, 43, 216, 24, TEXT, LV_TEXT_ALIGN_LEFT, view->heading);
    if (view->caption) ui_label(12, 81, 216, 16, view->color, LV_TEXT_ALIGN_LEFT, view->caption);
    if (view->title) {
        ui_box(12, 111, 216, 82, 9, SURFACE);
        ui_label(24, 122, 192, 16, TEXT, LV_TEXT_ALIGN_LEFT, view->title);
        ui_label(24, 147, 192, 14, MUTED, LV_TEXT_ALIGN_LEFT,
              view->body ? view->body : ui.version);
    }
    switch (screen) {
        case LP_SCREEN_PAIRING:
            ui.qr_deadline = state->pairing.deadline_ms;
            if (!ui_qr_code(state->pairing.passkey, state->pairing.numeric)) {
                ui_label(12, 72, 125, 16, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->select_device);
            }
            if (state->pairing.numeric) {
                ui.line[2] = ui_label(12, 202, 216, 16, MUTED, LV_TEXT_ALIGN_CENTER, "");
                break;
            }
            ui_label(141, 68, 87, 14, MUTED, LV_TEXT_ALIGN_RIGHT, ui.copy->passcode);
            ui.line[0] = ui_label(147, 85, 81, 44, AMBER, LV_TEXT_ALIGN_RIGHT, "");
            ui.line[1] = ui_label(147, 126, 81, 44, AMBER, LV_TEXT_ALIGN_RIGHT, "");
            ui.line[2] = ui_label(147, 169, 81, 28, MUTED, LV_TEXT_ALIGN_RIGHT, "");
            const lv_font_t *code_font = ui_font(44);
            lv_point_t zeroes, eights;
            lv_text_get_size(&zeroes, "000", code_font, -1, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            lv_text_get_size(&eights, "888", code_font, -1, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (zeroes.x > ui_unit(81) || eights.x > ui_unit(81)) code_font = ui_font(36);
            for (size_t i = 0; i < 2; ++i) {
                lv_obj_set_style_text_letter_space(ui.line[i], -1, 0);
                lv_obj_set_style_text_font(ui.line[i], code_font, 0);
                lv_label_set_long_mode(ui.line[i], LV_LABEL_LONG_CLIP);
            }
            lv_label_set_long_mode(ui.line[2], LV_LABEL_LONG_CLIP);
            break;
        case LP_SCREEN_USB_OPEN:
            ui.line[0] = ui_label(12, 210, 216, 24, MUTED, LV_TEXT_ALIGN_LEFT, "");
            break;
        case LP_SCREEN_CONNECTED:
        case LP_SCREEN_NO_DATA:
            ui_box(12, 103, 216, 46, 9, SURFACE);
            ui_box(12, 155, 216, 46, 9, SURFACE);
            ui_label(24, 109, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->reception);
            ui_label(24, 161, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->duration);
            ui.line[0] = ui_label(24, 125, 192, 20, screen == LP_SCREEN_CONNECTED ? LIME : TEXT,
                               LV_TEXT_ALIGN_LEFT, "");
            ui.line[1] = ui_label(24, 177, 192, 20, TEXT, LV_TEXT_ALIGN_LEFT, "");
            break;
        case LP_SCREEN_INFO:
            ui_box(12, 80, 216, 114, 9, SURFACE);
            ui_label(24, 91, 78, 14, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->firmware);
            ui_label(105, 91, 109, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.version);
            ui_box(24, 117, 192, 1, 0, DIVIDER);
            ui_label(24, 126, 60, 14, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->board);
            ui_label(88, 126, 126, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.board.board_name);
            ui_box(24, 151, 192, 1, 0, DIVIDER);
            ui_label(24, 161, 78, 14, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->rx);
            ui.line[0] = ui_label(104, 161, 110, 14, TEXT, LV_TEXT_ALIGN_RIGHT, "");
            break;
        case LP_SCREEN_RECEIVING:
            ui.line[0] = ui_label(12, 109, 216, 44, TEXT, LV_TEXT_ALIGN_LEFT, "");
            ui_box(12, 173, 216, 8, 4, DIVIDER);
            ui.progress = ui_box(12, 173, 1, 8, 4, LIME);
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
        ui.last_touch_ms = ui_now_ms();
        const lp_ui_state_t state = ui_snapshot();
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

/* Only an intentional press beginning and ending on the same view counts.
 * Redraws, boot-held keys and changed comparison tokens require release first. */
static lp_ui_key_t key;

static void read_key(lv_timer_t *timer)
{
    (void)timer;
    const uint32_t now = ui_now_ms();
    const lp_ui_press_t press = lp_ui_key_poll(&key, ui.board.key_down(), now);
    if (!press || !ui.drawn) return;
    const lp_ui_state_t state = ui_snapshot();
    const lp_ui_screen_t screen = lp_ui_first_run(lp_ui_screen(&state, ui.details, now),
                                                 lp_ui_needs_language());
    if (screen != ui.active) return;
    if (ui.menu_open) {
        if (!ui_ota_locks_menu(&state) && screen != LP_SCREEN_PAIRING &&
            screen != LP_SCREEN_SECURING) ui_key_menu_press(press);
        return;
    }
    if (screen == LP_SCREEN_LANGUAGE) {
        if (press == LP_PRESS_LONG) {
            commit_language(ui.roller);
        } else {
            unsigned next = (lv_roller_get_selected(ui.roller) + 1u) %
                            (ui_translation_count);
            lv_roller_set_selected(ui.roller, next, LV_ANIM_ON);
            lv_label_set_text(ui.language_prompt, ui_translations[next].prompt);
        }
        return;
    }
    if (screen == LP_SCREEN_PAIRING) {
        if (ui.comparison_token != state.pairing.comparison_token ||
            ui.qr_deadline != state.pairing.deadline_ms) return;
        if (ui.comparison_token) {
            lp_ble_compare(ui.comparison_token, press == LP_PRESS_LONG);
            return;
        }
    }
    const lp_ui_action_t action = lp_ui_action(screen, true);
    if (lp_ui_key_menu(action, press) && !ui_ota_locks_menu(&state)) {
        ui.key_item = KEY_INFO;
        ui.menu_page = MENU_INDEX;
        ui.menu_open = true;
        ui.drawn = false;
        return;
    }
    if ((action == LP_ACTION_PAIR || action == LP_ACTION_CANCEL_PAIR) && !state.pairing.local_pairing) return;
    if (action == LP_ACTION_RESTART && press != LP_PRESS_LONG) return;
    perform_action(action);
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    const lp_ui_state_t state = ui_snapshot();
    const uint32_t now = ui_now_ms();
    lp_settings_t settings = lp_settings_get();
    if (settings.revision != observed_settings_revision) {
        const lp_language_t previous_language = observed_settings_language;
        observed_settings_revision = settings.revision;
        observed_settings_language = settings.language;
        if (ui.compact) ui.menu_open = false;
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
    atomic_store(&ui_configured_language, next);
    if (ui.language != next) {
        int index = lp_language_index(next);
        ui.copy = &ui_translations[index < 0 ? 0 : index];
        ui.language = next;
        ui.drawn = false;
    }
    lp_ui_screen_t base = lp_ui_screen(&state, false, now);
    if (base == LP_SCREEN_PAIRING || base == LP_SCREEN_SECURING) {
        ui.details = false;
        if (ui.compact && ui.menu_open) {
            ui.menu_open = false;
            ui.drawn = false;
        }
    }
    if (ui.compact && ui.menu_open && now - ui.last_touch_ms >= 30000u) {
        ui.menu_open = false;
        ui.drawn = false;
    }
    lp_ui_screen_t screen = lp_ui_screen(&state, ui.details, now);
    screen = lp_ui_first_run(screen, lp_ui_needs_language());
    if (ui.menu_open && ui_ota_locks_menu(&state)) {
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
        key = (lp_ui_key_t){0};
        draw(screen, &state);
        if (ui.compact && ui.board.set_brightness)
            ui.board.set_brightness(ui.menu_open && ui.menu_page == MENU_DISPLAY ?
                                    ui.key_level : settings.brightness);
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
    if (ui.board.set_status_light)
        ui.board.set_status_light(lp_status_light(base, ui.sleeping || !settings.status_light));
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
                         state.packets_per_second > 999999 ? "/s" : ui.copy->rate);
                set_line(0, value);
            } else set_line(0, ui.copy->no_radio);
            const uint32_t elapsed = (now - state.connected_since_ms) / 1000u;
            snprintf(value, sizeof(value), "%02" PRIu32 ":%02" PRIu32 ":%02" PRIu32,
                     elapsed / 3600u, (elapsed / 60u) % 60u, elapsed % 60u);
            set_line(1, value);
            break;
        }
        case LP_SCREEN_INFO:
            snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                     state.packets_per_second > 9999 ? "/s" : ui.copy->rate);
            set_line(0, value);
            break;
        case LP_SCREEN_RECEIVING:
            snprintf(value, sizeof(value), "%u %%", (unsigned)state.ota_percent);
            set_line(0, value);
            if (ui.progress) {
                lv_obj_set_width(ui.progress, ui_unit((ui.compact ? 152 : 216) * state.ota_percent / 100));
                if (!state.ota_percent) lv_obj_add_flag(ui.progress, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_remove_flag(ui.progress, LV_OBJ_FLAG_HIDDEN);
            }
            break;
        default: break;
    }
    if (ui.menu_open) {
        if (ui.menu_page == MENU_OVERVIEW) {
            ui_set_menu_line(0, ui_link_status(&state));
            if (state.packets_per_second) {
                snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                         state.packets_per_second > 999999 ? "/s" : ui.copy->rate);
            } else {
                snprintf(value, sizeof(value), "%s", ui.copy->no_radio);
            }
            ui_set_menu_line(1, value);
            const uint32_t elapsed = (now - state.connected_since_ms) / 1000u;
            snprintf(value, sizeof(value), "%02" PRIu32 ":%02" PRIu32 ":%02" PRIu32,
                     elapsed / 3600u, (elapsed / 60u) % 60u, elapsed % 60u);
            ui_set_menu_line(2, state.pairing.link == LP_LINK_CONNECTED ? value : "--:--:--");
        } else if (ui.menu_page == MENU_RADIO) {
            if (state.packets_per_second) {
                snprintf(value, sizeof(value), "%" PRIu32 " %s", state.packets_per_second,
                         state.packets_per_second > 999999 ? "/s" : ui.copy->rate);
            } else {
                snprintf(value, sizeof(value), "%s", ui.copy->no_radio);
            }
            ui_set_menu_line(0, value);
            uint32_t counts[6] = {0};
            lp_settings_counts(counts);
            for (unsigned i = 0; i < 6; ++i) {
                snprintf(value, sizeof(value), "%" PRIu32, counts[i]);
                ui_set_menu_line(i + 1, value);
            }
        } else if (ui.menu_page == MENU_BLUETOOTH) {
            ui_set_menu_line(0, ui_link_status(&state));
        } else if (ui.menu_page == MENU_FIRMWARE) {
            ui_set_menu_line(0, ui_ota_status(state.ota));
            ui_set_menu_line(1, ui.version);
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
    ui.copy = &ui_translations[0];
    int w = lv_display_get_horizontal_resolution(ui.board.display);
    int h = lv_display_get_vertical_resolution(ui.board.display);
    unsigned sx = (unsigned)(w * 1000 / WIDTH), sy = (unsigned)(h * 1000 / HEIGHT);
    ui.compact = w < WIDTH && h >= 320 && w >= 172 && ui.board.key_down;
    ui.scale = ui.compact ? 1000 : (sx < sy ? sx : sy);
    ui.x_offset = (w - ui_unit(ui.compact ? 172 : WIDTH)) / 2;
    ui.y_offset = (h - ui_unit(ui.compact ? 320 : HEIGHT)) / 2;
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
    if (ui.board.key_down && !lv_timer_create(read_key, 20, NULL)) {
        lvgl_port_unlock();
        return;
    }
    if (lv_timer_create(refresh, 200, NULL)) {
        if (ui.board.touch && ui.board.set_brightness) {
            ui.original_touch_read = lv_indev_get_read_cb(ui.board.touch);
            lv_indev_set_read_cb(ui.board.touch, touch_read);
        }
        ui_state_publish(ui.board.touch != NULL);
        refresh(NULL);
        if (ui.board.set_brightness) ui.board.set_brightness(lp_settings_get().brightness);
    }
    lvgl_port_unlock();
}
