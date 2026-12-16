#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LP_LINK_BOOT, LP_LINK_READY, LP_LINK_WAITING, LP_LINK_PAIRING,
    LP_LINK_SECURING, LP_LINK_CONNECTED, LP_LINK_EXPIRED, LP_LINK_FAILED,
    LP_LINK_USB_REQUIRED, LP_LINK_USB_OPEN, LP_LINK_ERROR,
} lp_ui_link_t;

typedef enum {
    LP_OTA_IDLE, LP_OTA_RECEIVING, LP_OTA_VERIFYING, LP_OTA_STAGED,
    LP_OTA_BOOTING, LP_OTA_REJECTED, LP_OTA_INTERRUPTED, LP_OTA_ROLLBACK,
} lp_ui_ota_t;

typedef enum {
    LP_SCREEN_BOOT, LP_SCREEN_READY, LP_SCREEN_WAITING, LP_SCREEN_PAIRING,
    LP_SCREEN_SECURING, LP_SCREEN_CONNECTED, LP_SCREEN_NO_DATA, LP_SCREEN_EXPIRED,
    LP_SCREEN_FAILED, LP_SCREEN_USB_REQUIRED, LP_SCREEN_USB_OPEN, LP_SCREEN_ERROR, LP_SCREEN_INFO,
    LP_SCREEN_RECEIVING, LP_SCREEN_VERIFYING, LP_SCREEN_STAGED,
    LP_SCREEN_BOOTING, LP_SCREEN_REJECTED, LP_SCREEN_INTERRUPTED,
    LP_SCREEN_ROLLBACK, LP_SCREEN_LANGUAGE,
} lp_ui_screen_t;

typedef enum {
    LP_ACTION_NONE, LP_ACTION_INFO, LP_ACTION_BACK, LP_ACTION_PAIR,
    LP_ACTION_CANCEL_PAIR, LP_ACTION_RESTART,
} lp_ui_action_t;

typedef struct {
    lp_ui_link_t link;
    bool numeric;
    uint32_t comparison_token;
    uint32_t passkey;
    uint32_t deadline_ms;
    bool code_visible;
    bool local_pairing;
} lp_ui_pairing_t;

typedef struct {
    lp_ui_pairing_t pairing;
    lp_ui_ota_t ota;
    uint32_t packets_per_second;
    uint32_t connected_since_ms;
    uint8_t ota_percent;
} lp_ui_state_t;

lp_ui_screen_t lp_ui_screen(const lp_ui_state_t *state, bool details, uint32_t now_ms);
lp_ui_action_t lp_ui_action(lp_ui_screen_t screen, bool touch);
uint32_t lp_ui_seconds_left(uint32_t now_ms, uint32_t deadline_ms);
uint8_t lp_ui_progress(uint32_t received, uint32_t total);

// Stable NVS values. Zero means no language has been chosen yet.
typedef uint8_t lp_language_t;
enum { LP_LANG_UNSET = 0 };
int lp_language_index(lp_language_t id);
lp_language_t lp_language_at(unsigned index);
lp_language_t lp_language_decode(const uint8_t tag[2]);
lp_ui_screen_t lp_ui_first_run(lp_ui_screen_t screen, bool needs_language);

typedef enum { LP_PRESS_NONE, LP_PRESS_SHORT, LP_PRESS_LONG } lp_ui_press_t;
typedef struct {
    bool armed, down;
    uint32_t since, released;
    bool releasing;
} lp_ui_key_t;
bool lp_ui_key_menu(lp_ui_action_t action, lp_ui_press_t press);
lp_ui_press_t lp_ui_key_poll(lp_ui_key_t *key, bool down, uint32_t now);
