#include "ui_internal.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_system.h"
#include "lp_ble.h"

static const uint8_t brightness_steps[] = LP_CHOICES_BRIGHTNESS;

bool ui_ota_locks_menu(const lp_ui_state_t *state)
{
    return state->ota != LP_OTA_IDLE || state->pairing.comparison_token != 0;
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

const char *ui_menu_page_title(enum menu_page page)
{
    switch (page) {
        case MENU_INDEX: return ui.copy->menu_title;
        case MENU_OVERVIEW: return ui.copy->menu_items[0];
        case MENU_RADIO: return ui.copy->menu_items[1];
        case MENU_BLUETOOTH: return ui.copy->menu_items[2];
        case MENU_DISPLAY: return ui.copy->menu_items[3];
        case MENU_LANGUAGE: return ui.copy->menu_items[4];
        case MENU_SYSTEM: return ui.copy->menu_items[5];
        case MENU_FIRMWARE: return ui.copy->menu_items[6];
        case MENU_CONFIRM: return ui.copy->menu_items[ui.confirm_return_page == MENU_BLUETOOTH ? 2 : 5];
    }
    return ui.copy->menu_title;
}

static void menu_header(void)
{
    const int pad = ui.board.corner_inset;
    ui_logo(11 + pad, 9, pad ? 18 : 21);
    ui_label(37 + pad, 9, 155 - 2 * pad, 14, TEXT, LV_TEXT_ALIGN_LEFT, ui_menu_page_title(ui.menu_page));
    ui_box(12, 28, 216, 1, 0, DIVIDER);
    lv_obj_t *target = ui_box(202 - pad, 3, 32 + pad, 25, 4, INK);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(SURFACE), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, menu_navigate_click, LV_EVENT_CLICKED, NULL);
    ui_label(202 - pad, 7, 32, 16, MUTED, LV_TEXT_ALIGN_CENTER,
          ui.menu_page == MENU_INDEX ? "X" : "<");
}

bool ui_save_settings(lp_settings_t settings)
{
    if (!ui_store_settings(settings)) return false;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
    return true;
}

static void menu_select(lv_event_t *event)
{
    const lp_ui_state_t state = ui_snapshot();
    if (!ui.menu_open || ui_ota_locks_menu(&state)) return;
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

static void menu_select_row(int index, int y, const char *text)
{
    ui_menu_button(y, 28, text, 14, menu_select, (void *)(uintptr_t)index);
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
        menu_select_row(pages[i], 36 + row * 32, ui.copy->menu_items[i]);
        ++row;
    }
}

static void menu_card(int y, int height, const char *caption, int value_y,
                      unsigned value_font, lv_obj_t **value)
{
    ui_box(12, y, 216, height, 8, SURFACE);
    ui_label(24, y + 5, 192, 12, MUTED, LV_TEXT_ALIGN_LEFT, caption);
    *value = ui_label(24, value_y, 192, value_font, TEXT, LV_TEXT_ALIGN_LEFT, "");
}

const char *ui_link_status(const lp_ui_state_t *state)
{
    switch (state->pairing.link) {
        case LP_LINK_CONNECTED: return ui.copy->menu_connected;
        case LP_LINK_WAITING: return ui.copy->menu_waiting;
        case LP_LINK_PAIRING:
        case LP_LINK_SECURING: return ui.copy->menu_pairing;
        case LP_LINK_READY:
        case LP_LINK_EXPIRED:
        case LP_LINK_FAILED: return ui.copy->menu_ready;
        case LP_LINK_BOOT: return ui.copy->boot;
        case LP_LINK_USB_REQUIRED:
        case LP_LINK_USB_OPEN: return ui.copy->menu_waiting;
        case LP_LINK_ERROR: return ui.copy->menu_error;
    }
    return ui.copy->menu_disconnected;
}

static void menu_overview(void)
{
    menu_card(38, 53, ui.copy->menu_status, 59, 16, &ui.menu_line[0]);
    menu_card(98, 53, ui.copy->reception, 119, 20, &ui.menu_line[1]);
    menu_card(158, 53, ui.copy->duration, 179, 20, &ui.menu_line[2]);
}

static void menu_radio(void)
{
    ui_box(12, 38, 216, 45, 8, SURFACE);
    ui_label(24, 43, 110, 12, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->reception);
    ui.menu_line[0] = ui_label(24, 60, 192, 20, LIME, LV_TEXT_ALIGN_LEFT, "");
    uint32_t counts[6] = {0};
    lp_settings_counts(counts);
    for (unsigned i = 0; i < 6; ++i) {
        int y = 88 + (int)i * 28;
        ui_label(18, y, 120, 14, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->menu_families[i]);
        ui.menu_line[i + 1] = ui_label(142, y, 80, 14, TEXT, LV_TEXT_ALIGN_RIGHT, "");
    }
}

static void menu_forget_click(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = ui_snapshot();
    if (!ui.menu_open || ui_ota_locks_menu(&state)) return;
    ui.confirm_return_page = MENU_BLUETOOTH;
    ui.menu_command = MENU_COMMAND_FORGET_PAIRING;
    ui.menu_page = MENU_CONFIRM;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void menu_bluetooth(const lp_ui_state_t *state)
{
    menu_card(42, 72, ui.copy->menu_status, 64, 16, &ui.menu_line[0]);
    ui_menu_button(130, 48, ui.copy->menu_forget, 14, menu_forget_click, NULL);
    if (ui.menu_notice[0])
        ui_label(18, 188, 204, 14, RED, LV_TEXT_ALIGN_LEFT, ui.menu_notice);
    (void)state;
}

static void menu_set_display(lv_event_t *event)
{
    const lp_ui_state_t state = ui_snapshot();
    if (!lp_ui_has_backlight() || ui_ota_locks_menu(&state)) return;
    const int encoded = (int)(uintptr_t)lv_event_get_user_data(event);
    const unsigned setting = (unsigned)encoded / 2u;
    const bool increment = (encoded & 1) != 0;
    lp_settings_t settings = lp_settings_get();
    static const uint8_t brightness[] = LP_CHOICES_BRIGHTNESS;
    static const uint8_t dim[] = LP_CHOICES_DIM;
    static const uint8_t sleep[] = LP_CHOICES_SLEEP;
    uint8_t *fields[] = {&settings.brightness, &settings.dim, &settings.sleep};
    const uint8_t *choices[] = {brightness, dim, sleep};
    const unsigned counts[] = {sizeof brightness, sizeof dim, sizeof sleep};
    if (setting >= 3) return;
    unsigned count = counts[setting], i = 0;
    while (i < count && choices[setting][i] != *fields[setting]) ++i;
    *fields[setting] = choices[setting][(i + (increment ? 1u : count - 1u)) % count];
    if (ui_save_settings(settings)) {
        ui.last_touch_ms = ui_now_ms();
        if (ui.board.set_brightness && !ui.dimmed && !ui.sleeping)
            ui.board.set_brightness(settings.brightness);
    }
}

static void menu_adjust_button(int x, int y, const char *text, unsigned setting, bool increment)
{
    lv_obj_t *target = ui_box(x, y, 28, 28, 6, DIVIDER);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(MUTED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, menu_set_display, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)(setting * 2u + (increment ? 1u : 0u)));
    ui_label(x, y + 5, 28, 16, TEXT, LV_TEXT_ALIGN_CENTER, text);
}

static void format_timeout(char *buffer, size_t size, uint32_t seconds)
{
    if (!seconds) snprintf(buffer, size, "%s", ui.copy->menu_never);
    else snprintf(buffer, size, "%" PRIu32 " %s", seconds, ui.copy->menu_seconds);
}

static void menu_always_on(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = ui_snapshot();
    if (ui_ota_locks_menu(&state)) return;
    lp_settings_t settings = lp_settings_get();
    settings.dim = settings.sleep = 0;
    if (!ui_save_settings(settings)) {
        snprintf(ui.menu_notice, sizeof(ui.menu_notice), "%s", ui.copy->menu_error);
        ui.drawn = false;
    }
}

static void menu_display(const lp_settings_t *settings)
{
    const int ys[] = {40, 100, 160};
    const char *names[] = {ui.copy->menu_brightness, ui.copy->menu_dim, ui.copy->menu_sleep};
    char values[3][24];
    snprintf(values[0], sizeof(values[0]), "%u%%", (unsigned)settings->brightness);
    format_timeout(values[1], sizeof(values[1]), settings->dim);
    format_timeout(values[2], sizeof(values[2]), settings->sleep);
    for (unsigned i = 0; i < 3; ++i) {
        ui_box(12, ys[i], 216, 48, 8, SURFACE);
        ui_label(22, ys[i] + 4, 130, 14, MUTED, LV_TEXT_ALIGN_LEFT, names[i]);
        ui_label(22, ys[i] + 24, 128, 16, TEXT, LV_TEXT_ALIGN_LEFT, values[i]);
        menu_adjust_button(163, ys[i] + 10, "-", i, false);
        menu_adjust_button(195, ys[i] + 10, "+", i, true);
    }
    if (settings->dim || settings->sleep)
        ui_menu_button(216, 32, ui.copy->menu_always_on, 14, menu_always_on, NULL);
    else
        ui_label(22, 224, 196, 14, LIME, LV_TEXT_ALIGN_CENTER, ui.copy->menu_always_on);
}

void ui_set_menu_line(size_t index, const char *value)
{
    lv_obj_t *object = ui.menu_line[index];
    if (object && strcmp(value, lv_label_get_text(object)) != 0)
        lv_label_set_text(object, value);
}

static void menu_language_preview(lv_event_t *event)
{
    const lp_ui_state_t state = ui_snapshot();
    if (ui_ota_locks_menu(&state)) return;
    const unsigned index = lv_roller_get_selected(lv_event_get_target(event));
    if (index >= ui_translation_count) return;
    ui.menu_language_index = index;
    lv_label_set_text(lv_event_get_user_data(event), ui_translations[index].prompt);
}

static void menu_language_toggle(lv_event_t *event)
{
    (void)event;
    const lp_ui_state_t state = ui_snapshot();
    if (ui_ota_locks_menu(&state)) return;
    lp_settings_t settings = lp_settings_get();
    settings.automatic = !settings.automatic;
    if (ui_store_settings(settings)) {
        if (!ui.menu_line[0]) return;
        char text[64];
        snprintf(text, sizeof(text), "%s: %s", ui.copy->menu_sync,
                 settings.automatic ? ui.copy->menu_on : ui.copy->menu_off);
        lv_label_set_text(ui.menu_line[0], text);
    }
}

bool ui_save_language(lp_language_t id)
{
    if (lp_language_index(id) < 0) return false;
    lp_settings_t settings = lp_settings_get();
    if (id != settings.language) settings.automatic = false;
    settings.language = id;
    if (ui_save_settings(settings)) {
        atomic_store(&ui_configured_language, id);
        ui.menu_language_index = (unsigned)lp_language_index(id);
        return true;
    }
    return false;
}

static void menu_language_save(lv_event_t *event)
{
    const lp_ui_state_t state = ui_snapshot();
    if (ui_ota_locks_menu(&state)) return;
    lv_obj_t *roller = lv_event_get_user_data(event);
    const lp_language_t id = lp_language_at(lv_roller_get_selected(roller));
    ui_save_language(id);
}

static void menu_language(const lp_settings_t *settings)
{
    lv_obj_t *preview = ui_label(12, 40, 216, 14, MUTED, LV_TEXT_ALIGN_CENTER, ui.copy->prompt);
    lv_obj_t *roller = lv_roller_create(ui.screen);
    lv_obj_remove_style_all(roller);
    ui_place(roller, 12, 60);
    lv_obj_set_width(roller, ui_unit(216));
    lv_obj_set_height(roller, ui_unit(118));
    lv_obj_set_style_text_font(roller, ui_font(20), 0);
    lv_obj_set_style_text_align(roller, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(roller, ui_unit(12), 0);
    lv_obj_set_style_text_color(roller, lv_color_hex(MUTED), 0);
    lv_obj_set_style_bg_color(roller, lv_color_hex(SURFACE), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_radius(roller, ui_unit(8), LV_PART_SELECTED);
    lv_obj_set_style_text_color(roller, lv_color_hex(LIME), LV_PART_SELECTED);
    lv_obj_set_style_anim_duration(roller, 120, 0);
    lv_roller_set_options(roller, ui_language_names, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(roller, 3);
    unsigned index = settings->language ? (unsigned)lp_language_index(settings->language) : 0;
    if (index >= ui_translation_count) index = 0;
    ui.menu_language_index = index;
    lv_roller_set_selected(roller, index, LV_ANIM_OFF);
    lv_obj_add_event_cb(roller, menu_language_preview, LV_EVENT_VALUE_CHANGED, preview);

    char sync[64];
    snprintf(sync, sizeof(sync), "%s: %s", ui.copy->menu_sync,
             settings->automatic ? ui.copy->menu_on : ui.copy->menu_off);
    ui.menu_line[0] = ui_menu_button(185, 34, sync, 14, menu_language_toggle, NULL);
    ui_menu_button(226, 38, ui.copy->menu_confirm, 14, menu_language_save, roller);
}

static void menu_system_command(lv_event_t *event)
{
    const enum menu_command command = (enum menu_command)(uintptr_t)lv_event_get_user_data(event);
    const lp_ui_state_t state = ui_snapshot();
    if (!ui.menu_open || ui_ota_locks_menu(&state) || command == MENU_COMMAND_NONE) return;
    ui.confirm_return_page = MENU_SYSTEM;
    ui.menu_command = command;
    ui.menu_page = MENU_CONFIRM;
    ui.menu_notice[0] = '\0';
    ui.drawn = false;
}

static void menu_system(void)
{
    ui_box(12, 38, 216, 58, 8, SURFACE);
    ui_label(22, 43, 70, 14, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->firmware);
    ui_label(94, 43, 124, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.version);
    ui_label(22, 68, 60, 14, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->board);
    ui_label(86, 68, 132, 14, TEXT, LV_TEXT_ALIGN_RIGHT, ui.board.board_name);
    ui_menu_button(108, 42, ui.copy->menu_restart, 14, menu_system_command,
                (void *)(uintptr_t)MENU_COMMAND_RESTART);
    ui_menu_button(158, 48, ui.copy->menu_factory_reset, 14, menu_system_command,
                (void *)(uintptr_t)MENU_COMMAND_FACTORY_RESET);
}

const char *ui_ota_status(lp_ui_ota_t ota)
{
    switch (ota) {
        case LP_OTA_IDLE: return ui.copy->menu_update_ready;
        case LP_OTA_RECEIVING: return ui.copy->menu_update_receiving;
        case LP_OTA_VERIFYING: return ui.copy->menu_update_verifying;
        case LP_OTA_STAGED: return ui.copy->menu_update_staged;
        case LP_OTA_BOOTING: return ui.copy->menu_update_receiving;
        case LP_OTA_REJECTED: return ui.copy->menu_update_rejected;
        case LP_OTA_INTERRUPTED: return ui.copy->menu_update_interrupted;
        case LP_OTA_ROLLBACK: return ui.copy->menu_update_rollback;
    }
    return ui.copy->menu_update_ready;
}

static void menu_firmware(const lp_ui_state_t *state)
{
    menu_card(42, 66, ui.copy->menu_status, 66, 14, &ui.menu_line[0]);
    menu_card(122, 66, ui.copy->firmware, 146, 20, &ui.menu_line[1]);
    ui_set_menu_line(0, ui_ota_status(state->ota));
    ui_set_menu_line(1, ui.version);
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
    const lp_ui_state_t state = ui_snapshot();
    if (ui_ota_locks_menu(&state) || ui.menu_command == MENU_COMMAND_NONE) return;
    if (lp_settings_command((uint8_t)ui.menu_command)) {
        ui.menu_open = false;
        ui.menu_command = MENU_COMMAND_NONE;
        ui.drawn = false;
    } else {
        strncpy(ui.menu_notice, ui.copy->menu_error, sizeof(ui.menu_notice) - 1);
        ui.menu_notice[sizeof(ui.menu_notice) - 1] = '\0';
        ui.drawn = false;
    }
}

static void menu_confirm(void)
{
    const char *message = ui.menu_command == MENU_COMMAND_FORGET_PAIRING ? ui.copy->menu_confirm_forget :
                          ui.menu_command == MENU_COMMAND_FACTORY_RESET ? ui.copy->menu_confirm_factory_reset :
                          ui.copy->menu_confirm_restart;
    ui_box(12, 48, 216, 104, 8, SURFACE);
    ui_label(24, 65, 192, 16, TEXT, LV_TEXT_ALIGN_CENTER, message);
    if (ui.menu_notice[0]) ui_label(24, 130, 192, 14, RED, LV_TEXT_ALIGN_CENTER, ui.menu_notice);
    const char *action = ui.menu_command == MENU_COMMAND_FORGET_PAIRING ? ui.copy->menu_forget :
                         ui.menu_command == MENU_COMMAND_FACTORY_RESET ? ui.copy->menu_factory_reset :
                         ui.copy->menu_restart;
    ui_menu_button(172, 38, action, 14, menu_confirm_button, (void *)(uintptr_t)1);
    ui_menu_button(218, 38, ui.copy->menu_cancel, 14, menu_confirm_button, NULL);
}

void ui_draw_menu(const lp_ui_state_t *state)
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
        ui_label(18, 248, 204, 12, RED, LV_TEXT_ALIGN_LEFT, ui.menu_notice);
}

void ui_key_menu_draw(void)
{
    if (ui.menu_page == MENU_LANGUAGE) {
        ui_draw_languages();
        lv_roller_set_selected(ui.roller, ui.menu_language_index, LV_ANIM_OFF);
        lv_label_set_text(ui.language_prompt, ui_translations[ui.menu_language_index].prompt);
        return;
    }
    if (ui.menu_page == MENU_DISPLAY) {
        char percent[8];
        snprintf(percent, sizeof(percent), "%u%%", (unsigned)ui.key_level);
        ui_compact_text(55, 55, 20, TEXT, ui.copy->menu_brightness);
        ui_compact_text(135, 50, 36, LIME, percent);
    } else if (ui.menu_page == MENU_RADIO) {
        ui_compact_text(14, 38, 16, TEXT, ui_menu_page_title(MENU_RADIO));
        for (unsigned i = 0; i < 6; ++i) {
            ui_label(10, 55 + i * 31, 66, 12, MUTED, LV_TEXT_ALIGN_LEFT, ui.copy->menu_families[i]);
            ui.menu_line[i + 1] = ui_label(76, 55 + i * 31, 86, 12, TEXT, LV_TEXT_ALIGN_RIGHT, "");
        }
        ui_key_hint(266, "BOOT", ui.copy->actions[LP_ACTION_BACK], LIME);
        return;
    } else {
        const char *items[] = {ui.copy->actions[LP_ACTION_INFO], ui_menu_page_title(MENU_RADIO),
                               ui.copy->menu_brightness, ui_menu_page_title(MENU_LANGUAGE),
                               ui.copy->actions[LP_ACTION_BACK]};
        ui_compact_text(10, 30, 20, TEXT, ui.copy->menu_title);
        for (unsigned i = 0; i < KEY_COUNT; ++i) {
            int y = 44 + 37 * i;
            if (i == ui.key_item) ui_box(6, y, 160, 36, 8, SURFACE);
            ui_compact_text(y + 2, 32, 16, i == ui.key_item ? LIME : TEXT, items[i]);
        }
    }
    ui_key_hint(235, "BOOT", ">", TEXT);
    ui_key_hint(272, "BOOT 1 s", "OK", LIME);
}

void ui_key_menu_press(lp_ui_press_t press)
{
    bool accept = press == LP_PRESS_LONG;
    ui.drawn = false;
    if (ui.menu_page == MENU_INDEX) {
        if (!accept) {
            ui.key_item = (ui.key_item + 1) % KEY_COUNT;
            return;
        }
        switch (ui.key_item) {
            case KEY_INFO: ui.menu_open = false; ui.details = true; break;
            case KEY_RADIO: ui.menu_page = MENU_RADIO; break;
            case KEY_LEVEL:
                ui.key_level = lp_settings_get().brightness;
                ui.menu_page = MENU_DISPLAY;
                break;
            case KEY_LANGUAGE: {
                int index = lp_language_index(ui.language);
                ui.menu_language_index = index < 0 ? 0u : (unsigned)index;
                ui.menu_page = MENU_LANGUAGE;
                break;
            }
            case KEY_EXIT: ui.menu_open = false; break;
        }
        return;
    }
    if (ui.menu_page == MENU_DISPLAY) {
        if (!accept) {
            unsigned i = 0;
            while (i < sizeof brightness_steps && brightness_steps[i] <= ui.key_level) ++i;
            ui.key_level = brightness_steps[i % sizeof brightness_steps];
            return;
        }
        lp_settings_t settings = lp_settings_get();
        settings.brightness = ui.key_level;
        if (!ui_save_settings(settings)) return;
    } else if (ui.menu_page == MENU_LANGUAGE) {
        if (!accept) {
            ui.menu_language_index = (ui.menu_language_index + 1) % ui_translation_count;
            return;
        }
        if (!ui_save_language(lp_language_at(ui.menu_language_index))) return;
    }
    ui.menu_page = MENU_INDEX;
}
