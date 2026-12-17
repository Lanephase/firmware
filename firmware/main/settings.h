#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint32_t revision;
    uint8_t brightness, dim, sleep, language;
    bool automatic;
    bool status_light;
} lp_settings_t;

enum {
    LP_SETTINGS_VERSION = 1, LP_SETTINGS_SIZE = 40,
    LP_DISPLAY = 1, LP_TOUCH = 2, LP_RESTART = 4, LP_FORGET = 8, LP_RESET = 16,
    LP_BRIGHTNESS = 32, LP_IDLE_TIMERS = 64,
};

enum {
    LP_SETTINGS_EXTENSION_VERSION = 2,
    LP_SETTINGS_EXTENSION_READ_SIZE = 42,
    LP_SETTINGS_EXTENSION_WRITE_SIZE = 13,
    LP_SETTINGS_FEATURE_STATUS_LIGHT = 1,
};

bool lp_settings_init(void);
lp_settings_t lp_settings_get(void);
bool lp_settings_set(lp_settings_t value);
bool lp_settings_command(uint8_t command);
void lp_settings_counts(uint32_t counts[6]);
void lp_settings_rate(uint32_t rate);
bool lp_settings_read(uint8_t out[LP_SETTINGS_SIZE]);
bool lp_settings_write(const uint8_t *bytes, size_t length);
bool lp_settings_read_extension(uint8_t out[LP_SETTINGS_EXTENSION_READ_SIZE]);
bool lp_settings_write_extension(const uint8_t *bytes, size_t length);
bool lp_settings_forgetting(void);
bool lp_settings_forgot(void);
bool lp_update_pending(void);
bool lp_update_staged(void);
bool lp_update_reserve_restart(bool restart_only);
void lp_update_release_restart(void);
