/* Shared by the UI translation units. Not part of the receiver's UI API (ui.h). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_lvgl_port.h"
#include "lp_controls.h"
#include "ui.h"
#include "display.h"
#include "../settings.h"

enum {
    INK = 0x101916, SURFACE = 0x192622, DIVIDER = 0x34453E, TEXT = 0xf2f7f1,
    MUTED = 0xa9bdb1, LIME = 0xc9f467, MINT = 0x78e4af, AMBER = 0xffcf73, RED = 0xff8e86,
    WIDTH = 240, HEIGHT = 280, QR_VERSION = 6, QR_MARGIN = 4,
};

enum key_item { KEY_INFO, KEY_RADIO, KEY_LEVEL, KEY_LANGUAGE, KEY_LOGGER, KEY_USB, KEY_EXIT, KEY_COUNT };

enum menu_page {
    MENU_INDEX, MENU_OVERVIEW, MENU_LOGGER, MENU_DISPLAY, MENU_LANGUAGE, MENU_SYSTEM, MENU_CONFIRM,
    MENU_RADIO, // Key menu only; the touch overview includes the counters.
};

/* Live labels of the overview and radio pages. Language reuses the first one. */
enum { MENU_LINE_LINK, MENU_LINE_DURATION, MENU_LINE_RATE, MENU_LINE_COUNTS };

enum menu_command { MENU_COMMAND_NONE, MENU_COMMAND_RESTART = 1,
                    MENU_COMMAND_FORGET_PAIRING = 2, MENU_COMMAND_FACTORY_RESET = 3 };

struct view {
    const char *heading, *caption, *title, *body;
    uint32_t color;
};

struct logger_copy {
    const char *title;
    const char *recording;
    const char *stopped;
    const char *unavailable;
    const char *storage;
    const char *no_storage;
    const char *sd;
    const char *flash;
    const char *both;
    const char *packets;
    const char *bytes;
    const char *drops;
    const char *free;
    const char *elapsed;
    const char *local_time;
    const char *start;
    const char *stop;
};

struct translation {
    struct logger_copy logger;
    const char *compare, *yes, *no;
    const char *prompt, *firmware, *board, *pair, *keep_on, *boot;
    const char *select_device, *passcode, *reception, *duration, *rx, *rate, *no_radio;
    const char *menu_title, *menu_confirm, *menu_cancel;
    const char *menu_sync, *menu_on, *menu_off, *menu_never, *menu_seconds;
    const char *menu_brightness, *menu_dim, *menu_sleep, *menu_always_on;
    const char *menu_connected, *menu_disconnected, *menu_ready, *menu_waiting;
    const char *menu_pairing, *menu_error, *menu_forget, *menu_restart, *menu_factory_reset;
    const char *menu_confirm_forget, *menu_confirm_restart, *menu_confirm_factory_reset;
    const char *menu_families[6];
    const char *menu_items[5];
    const char *actions[LP_ACTION_RESTART + 1];
    struct view views[LP_SCREEN_LANGUAGE + 1];
};

/* All LVGL objects and navigation are owned by the LVGL task. */
struct ui_context {
    lp_ui_display_t board;
    bool compact;
    lv_obj_t *roller, *language_prompt;
    lv_obj_t *screen, *line[3], *progress;
    lv_obj_t *menu_line[MENU_LINE_COUNTS + 6];
    lv_obj_t *logger_dot, *logger_toggle, *logger_key_hint;
    lv_draw_buf_t *qr_buffer;
    uint32_t qr_deadline, comparison_token;
    lv_image_dsc_t logo;
    bool details, drawn, dimmed, sleeping, suppress_touch;
    bool menu_open;
    unsigned key_item;
    uint8_t key_level;
    enum menu_page menu_page;
    enum menu_command menu_command;
    unsigned menu_language_index;
    char menu_notice[48];
    uint32_t last_touch_ms;
    lv_indev_read_cb_t original_touch_read;
    lp_ui_screen_t active;
    unsigned scale;
    lp_language_t language;
    const struct translation *copy;
    int x_offset, y_offset;
    char device[12], version[32];
};
extern struct ui_context ui;

/* Translation tables, generated into translations.inc and defined in ui.c. */
extern const struct translation *const ui_translations;
extern const size_t ui_translation_count;
extern const char *const ui_language_names;

/* state.c: state shared with other tasks. */
extern _Atomic lp_language_t ui_configured_language;
void ui_state_publish(bool touch);
uint32_t ui_now_ms(void);
lp_ui_state_t ui_snapshot(void);

/* widgets.c: scaled drawing primitives. LVGL task only. */
int ui_unit(int n);
const lv_font_t *ui_font(unsigned px);
void ui_place(lv_obj_t *obj, int x, int y);
lv_obj_t *ui_box(int x, int y, int w, int h, int radius, uint32_t color);
lv_obj_t *ui_label(int x, int y, int width, unsigned px, uint32_t color, lv_text_align_t alignment, const char *text);
void ui_logo(int x, int y, int width);
bool ui_qr_code(uint32_t passkey, bool numeric);
lv_obj_t *ui_menu_button(int y, int height, const char *text, int px, lv_event_cb_t callback, void *user_data);
void ui_key_hint(int y, const char *key, const char *text, uint32_t color);
lv_obj_t *ui_compact_text(int y, int height, int px, uint32_t color, const char *text);

/* menu.c: settings menu (touch pages and key menu). LVGL task only. */
bool ui_ota_locks_menu(const lp_ui_state_t *state);
const char *ui_menu_page_title(enum menu_page page);
bool ui_save_settings(lp_settings_t settings);
const char *ui_link_status(const lp_ui_state_t *state);
void ui_set_menu_line(size_t index, const char *value);
bool ui_save_language(lp_language_t id);
void ui_access_tick(void);
void ui_draw_menu(void);
void ui_key_menu_draw(void);
void ui_key_menu_press(lp_ui_press_t press);
void ui_logger_refresh(void);

/* compact.c: narrow key-driven panels. LVGL task only. */
void ui_compact_screen(lp_ui_screen_t screen, const lp_ui_state_t *state, const struct view *view);

/* ui.c */
void ui_draw_languages(void);
bool ui_store_settings(lp_settings_t settings);
