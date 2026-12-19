#include "ui_internal.h"

#include <stdio.h>
#include <string.h>
#include "src/libs/qrcode/qrcodegen.h"

static const char PAIR_PREFIX[] = "lanephase://pair/";

LV_FONT_DECLARE(lp_12)
LV_FONT_DECLARE(lp_14)
LV_FONT_DECLARE(lp_16)
LV_FONT_DECLARE(lp_20)
LV_FONT_DECLARE(lp_24)

int ui_unit(int n) { return (n * (int)ui.scale + 500) / 1000; }

const lv_font_t *ui_font(unsigned px)
{
    static const struct { unsigned px; const lv_font_t *face; } fonts[] = {
        {12, &lv_font_montserrat_12}, {14, &lv_font_montserrat_14},
        {16, &lv_font_montserrat_16}, {20, &lv_font_montserrat_20},
        {24, &lv_font_montserrat_24}, {28, &lv_font_montserrat_28},
        {36, &lv_font_montserrat_36}, {44, &lv_font_montserrat_44},
        {48, &lv_font_montserrat_48},
    };
    unsigned size = ui_unit((int)px);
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

void ui_place(lv_obj_t *obj, int x, int y)
{
    lv_obj_set_pos(obj, ui.x_offset + ui_unit(x), ui.y_offset + ui_unit(y));
}

lv_obj_t *ui_box(int x, int y, int w, int h, int radius, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(ui.screen);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ui_place(obj, x, y);
    lv_obj_set_size(obj, ui_unit(w), ui_unit(h));
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_radius(obj, ui_unit(radius), 0);
    return obj;
}

lv_obj_t *ui_label(int x, int y, int width, unsigned px, uint32_t color,
                       lv_text_align_t alignment, const char *text)
{
    lv_obj_t *obj = lv_label_create(ui.screen);
    ui_place(obj, x, y);
    lv_obj_set_width(obj, ui_unit(width));
    lv_obj_set_style_text_font(obj, ui_font(px), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(obj, alignment, 0);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_WRAP);
    lv_label_set_text(obj, text);
    return obj;
}

void ui_logo(int x, int y, int width)
{
    lv_obj_t *obj = lv_image_create(ui.screen);
    ui_place(obj, x, y);
    lv_image_set_src(obj, &ui.logo);
    lv_image_set_pivot(obj, 0, 0);
    lv_image_set_scale(obj, ui_unit(width) * LV_SCALE_NONE / ui.logo.header.w);
}

/* Rasterize the URI to integer modules with four quiet modules on all sides. */
bool ui_qr_code(uint32_t passkey, bool numeric)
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
    const int module = ui_unit(147) / (size + 2 * QR_MARGIN);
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
    if (ui.compact) {
        lv_obj_set_pos(qr, ui.x_offset + (172 - (int)side) / 2, ui.y_offset + 81);
        return true;
    }
    lv_obj_set_pos(qr, ui.x_offset + (numeric ? ui_unit(120) - (int)side / 2 : ui_unit(12) - QR_MARGIN * module), ui.y_offset + ui_unit(numeric ? 54 : 60));
    return true;
}

lv_obj_t *ui_menu_button(int y, int height, const char *text, int px,
                             lv_event_cb_t callback, void *user_data)
{
    int pad = y + height >= 260 ? ui.board.corner_inset / 2 : 0;
    lv_obj_t *target = ui_box(12 + pad, y, 216 - 2 * pad, height, 10, SURFACE);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(target, lv_color_hex(DIVIDER), LV_STATE_PRESSED);
    lv_obj_add_event_cb(target, callback, LV_EVENT_CLICKED, user_data);
    return ui_label(22, y + (height - px - 2) / 2, 196, px, TEXT, LV_TEXT_ALIGN_LEFT, text);
}

void ui_key_hint(int y, const char *key, const char *text, uint32_t color)
{
    int key_width = strlen(key) > 4 ? 65 : 42;
    ui_label(10, y, key_width, 12, MUTED, LV_TEXT_ALIGN_LEFT, key);
    ui_label(10 + key_width, y, 152 - key_width, 12, color, LV_TEXT_ALIGN_RIGHT, text);
}

/* Narrow portrait panels use native pixels. Keep the same screen model, text,
 * palette, status line updates and action handlers as the touch layout. */
lv_obj_t *ui_compact_text(int y, int height, int px, uint32_t color, const char *text)
{
    lv_point_t bounds;
    while (px > 12) {
        lv_text_get_size(&bounds, text, ui_font(px), 0, 0, 152, LV_TEXT_FLAG_NONE);
        if (bounds.y <= height) break;
        --px;
    }
    lv_obj_t *item = ui_label(10, y, 152, px, color, LV_TEXT_ALIGN_CENTER, text);
    lv_obj_set_style_text_line_space(item, 0, 0);
    return item;
}
