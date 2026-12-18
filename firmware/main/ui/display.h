#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    lv_display_t *display;
    lv_indev_t *touch;
    bool (*key_down)(void);
    void (*set_status_light)(uint32_t rgb);
    void (*set_brightness)(uint8_t percent);
    const char *board_name;
    uint8_t corner_inset; // Extra horizontal margin at the top and bottom, in design units.
} lp_ui_display_t;

esp_err_t lp_ui_board_init(lp_ui_display_t *out);
