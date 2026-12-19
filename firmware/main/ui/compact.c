#include "ui_internal.h"

#include <stdio.h>
#include <string.h>


void ui_compact_screen(lp_ui_screen_t screen, const lp_ui_state_t *state, const struct view *view)
{
    if (screen == LP_SCREEN_BOOT) {
        ui_logo(24, 78, 124);
        ui_compact_text(166, 34, 24, TEXT, "Lanephase");
        ui_compact_text(205, 56, 14, MUTED, ui.copy->boot);
        return;
    }
    ui_logo(8, 13, 17);
    ui_label(27, 12, 66, 12, TEXT, LV_TEXT_ALIGN_LEFT, "Lanephase");
    lv_obj_t *id = ui_label(95, 12, 56, 12, MUTED, LV_TEXT_ALIGN_RIGHT,
                         strlen(ui.device) == 7 ? ui.device : "---");
    lv_obj_set_style_text_letter_space(id, -1, 0);
    ui_box(154, 15, 9, 9, 5, screen == LP_SCREEN_LANGUAGE ? LIME : view->color);
    ui_box(10, 34, 152, 1, 0, DIVIDER);
    if (screen == LP_SCREEN_LANGUAGE) {
        ui_draw_languages();
        return;
    }
    ui.comparison_token = state->pairing.comparison_token;
    if (screen == LP_SCREEN_PAIRING) {
        ui.qr_deadline = state->pairing.deadline_ms;
        if (ui.comparison_token) {
            ui_compact_text(62, 54, 20, TEXT, ui.copy->compare);
            ui.line[0] = ui_compact_text(124, 45, 36, AMBER, "");
            ui.line[2] = ui_compact_text(181, 30, 20, MUTED, "");
            ui_key_hint(229, "BOOT", ui.copy->no, TEXT);
            ui_key_hint(270, "BOOT 1 s", ui.copy->yes, LIME);
            return;
        }
        ui_compact_text(40, 42, 16, TEXT, view->heading);
        if (!ui_qr_code(state->pairing.passkey, state->pairing.numeric))
            ui_compact_text(120, 65, 16, MUTED, ui.copy->select_device);
        if (!state->pairing.numeric) {
            ui.line[0] = ui_label(10, 229, 74, 20, AMBER, LV_TEXT_ALIGN_RIGHT, "");
            ui.line[1] = ui_label(88, 229, 74, 20, AMBER, LV_TEXT_ALIGN_LEFT, "");
        }
        ui.line[2] = ui_compact_text(state->pairing.numeric ? 237 : 254, 28, 20, MUTED, "");
    } else {
        ui_compact_text(46, 55, 20, TEXT, view->heading);
        if (view->caption) ui_compact_text(103, 37, 14, view->color, view->caption);
        if (view->title) {
            ui_box(6, 116, 160, 111, 10, SURFACE);
            ui_compact_text(125, 40, 16, TEXT, view->title);
            ui_compact_text(167, 56, 14, MUTED, view->body ? view->body : ui.version);
        }
        switch (screen) {
            case LP_SCREEN_CONNECTED:
            case LP_SCREEN_NO_DATA:
                ui_box(6, 144, 160, 62, 8, SURFACE);
                ui_box(6, 214, 160, 62, 8, SURFACE);
                ui_compact_text(150, 18, 12, MUTED, ui.copy->reception);
                ui_compact_text(220, 18, 12, MUTED, ui.copy->duration);
                ui.line[0] = ui_compact_text(173, 30, 16, state->packets_per_second ? LIME : TEXT, "");
                ui.line[1] = ui_compact_text(241, 30, 20, TEXT, "");
                break;
            case LP_SCREEN_INFO:
                ui_compact_text(104, 20, 12, MUTED, ui.copy->firmware);
                ui_compact_text(123, 40, 14, TEXT, ui.version);
                ui_compact_text(167, 18, 12, MUTED, ui.copy->board);
                ui_compact_text(187, 23, 16, TEXT, ui.board.board_name);
                ui_compact_text(219, 18, 12, MUTED, ui.copy->rx);
                ui.line[0] = ui_compact_text(239, 30, 16, TEXT, "");
                break;
            case LP_SCREEN_USB_OPEN:
                ui.line[0] = ui_compact_text(244, 30, 20, MUTED, "");
                break;
            case LP_SCREEN_RECEIVING:
                ui.line[0] = ui_compact_text(154, 50, 36, TEXT, "");
                ui_box(10, 210, 152, 8, 4, DIVIDER);
                ui.progress = ui_box(10, 210, 1, 8, 4, LIME);
                /* fall through */
            case LP_SCREEN_VERIFYING:
                ui_compact_text(253, 48, 16, MUTED, ui.copy->keep_on);
                break;
            default: break;
        }
    }
    lp_ui_action_t action = lp_ui_action(screen, ui.board.key_down != NULL);
    if (action == LP_ACTION_PAIR && state->ota == LP_OTA_IDLE) {
        if (state->pairing.local_pairing) ui_key_hint(241, "BOOT", ui.copy->pair, TEXT);
        ui_key_hint(275, "BOOT 1 s", ui.copy->menu_title, LIME);
        return;
    }
    if ((action == LP_ACTION_PAIR || action == LP_ACTION_CANCEL_PAIR) && !state->pairing.local_pairing) return;
    if (action == LP_ACTION_INFO && state->ota == LP_OTA_IDLE) {
        ui_key_hint(281, "BOOT", ui.copy->menu_title, LIME);
        return;
    }
    if (action) ui_key_hint(action == LP_ACTION_RESTART ? 270 : 281, action == LP_ACTION_RESTART ? "BOOT 1 s" : "BOOT",
                         action == LP_ACTION_PAIR ? ui.copy->pair : ui.copy->actions[action], LIME);
}
