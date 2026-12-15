#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    lv_display_t *display;
    lv_indev_t *touch;
    void (*set_brightness)(uint8_t percent);
    const char *board_name;
} lp_ui_display_t;

esp_err_t lp_ui_board_init(lp_ui_display_t *out);
