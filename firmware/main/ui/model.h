#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    CITS_LINK_BOOT, CITS_LINK_READY, CITS_LINK_WAITING, CITS_LINK_PAIRING,
    CITS_LINK_SECURING, CITS_LINK_CONNECTED, CITS_LINK_EXPIRED, CITS_LINK_FAILED,
    CITS_LINK_USB_REQUIRED, CITS_LINK_USB_OPEN, CITS_LINK_ERROR,
} cits_ui_link_t;

typedef enum {
    CITS_OTA_IDLE, CITS_OTA_RECEIVING, CITS_OTA_VERIFYING, CITS_OTA_STAGED,
    CITS_OTA_BOOTING, CITS_OTA_REJECTED, CITS_OTA_INTERRUPTED, CITS_OTA_ROLLBACK,
} cits_ui_ota_t;

typedef enum {
    CITS_SCREEN_BOOT, CITS_SCREEN_READY, CITS_SCREEN_WAITING, CITS_SCREEN_PAIRING,
    CITS_SCREEN_SECURING, CITS_SCREEN_CONNECTED, CITS_SCREEN_NO_DATA, CITS_SCREEN_EXPIRED,
    CITS_SCREEN_FAILED, CITS_SCREEN_USB_REQUIRED, CITS_SCREEN_USB_OPEN, CITS_SCREEN_ERROR, CITS_SCREEN_INFO,
    CITS_SCREEN_RECEIVING, CITS_SCREEN_VERIFYING, CITS_SCREEN_STAGED,
    CITS_SCREEN_BOOTING, CITS_SCREEN_REJECTED, CITS_SCREEN_INTERRUPTED,
    CITS_SCREEN_ROLLBACK, CITS_SCREEN_LANGUAGE,
} cits_ui_screen_t;

typedef enum {
    CITS_ACTION_NONE, CITS_ACTION_INFO, CITS_ACTION_BACK, CITS_ACTION_PAIR,
    CITS_ACTION_CANCEL_PAIR, CITS_ACTION_RESTART,
} cits_ui_action_t;

typedef struct {
    cits_ui_link_t link;
    uint32_t passkey;
    uint32_t deadline_ms;
    bool code_visible;
    bool local_pairing;
} cits_ui_pairing_t;

typedef struct {
    cits_ui_pairing_t pairing;
    cits_ui_ota_t ota;
    uint32_t packets_per_second;
    uint32_t connected_since_ms;
    uint8_t ota_percent;
} cits_ui_state_t;

cits_ui_screen_t cits_ui_screen(const cits_ui_state_t *state, bool details, uint32_t now_ms);
cits_ui_action_t cits_ui_action(cits_ui_screen_t screen, bool touch);
uint32_t cits_ui_seconds_left(uint32_t now_ms, uint32_t deadline_ms);
uint8_t cits_ui_progress(uint32_t received, uint32_t total);

// Stable NVS values. Zero means no language has been chosen yet.
typedef uint8_t cits_language_t;
enum { CITS_LANG_UNSET = 0 };
int cits_language_index(cits_language_t id);
cits_language_t cits_language_at(unsigned index);
cits_language_t cits_language_decode(const uint8_t tag[2]);
cits_ui_screen_t cits_ui_first_run(cits_ui_screen_t screen, bool needs_language);
