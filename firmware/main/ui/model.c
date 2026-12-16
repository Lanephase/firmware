#include "model.h"

uint32_t lp_ui_seconds_left(uint32_t now_ms, uint32_t deadline_ms)
{
    uint32_t remaining = deadline_ms - now_ms;
    return remaining <= INT32_MAX ? (remaining + 999u) / 1000u : 0;
}

uint8_t lp_ui_progress(uint32_t received, uint32_t total)
{
    if (!total) return 0;
    return received >= total ? 100 : (uint8_t)(((uint64_t)received * 100) / total);
}

lp_ui_screen_t lp_ui_screen(const lp_ui_state_t *s, bool details, uint32_t now_ms)
{
    switch (s->ota) {
        case LP_OTA_RECEIVING: return LP_SCREEN_RECEIVING;
        case LP_OTA_VERIFYING: return LP_SCREEN_VERIFYING;
        case LP_OTA_STAGED: return LP_SCREEN_STAGED;
        case LP_OTA_BOOTING: return LP_SCREEN_BOOTING;
        default: break;
    }
    if (details) return LP_SCREEN_INFO;
    switch (s->ota) {
        case LP_OTA_REJECTED: return LP_SCREEN_REJECTED;
        case LP_OTA_INTERRUPTED: return LP_SCREEN_INTERRUPTED;
        case LP_OTA_ROLLBACK: return LP_SCREEN_ROLLBACK;
        default: break;
    }
    switch (s->pairing.link) {
        case LP_LINK_BOOT: return LP_SCREEN_BOOT;
        case LP_LINK_READY: return LP_SCREEN_READY;
        case LP_LINK_WAITING: return LP_SCREEN_WAITING;
        case LP_LINK_PAIRING:
            if (!lp_ui_seconds_left(now_ms, s->pairing.deadline_ms)) return LP_SCREEN_EXPIRED;
            return s->pairing.code_visible ? LP_SCREEN_PAIRING : LP_SCREEN_SECURING;
        case LP_LINK_SECURING: return LP_SCREEN_SECURING;
        case LP_LINK_CONNECTED: return s->packets_per_second ? LP_SCREEN_CONNECTED : LP_SCREEN_NO_DATA;
        case LP_LINK_EXPIRED: return LP_SCREEN_EXPIRED;
        case LP_LINK_FAILED: return LP_SCREEN_FAILED;
        case LP_LINK_USB_REQUIRED: return LP_SCREEN_USB_REQUIRED;
        case LP_LINK_USB_OPEN:
            return lp_ui_seconds_left(now_ms, s->pairing.deadline_ms) ?
                   LP_SCREEN_USB_OPEN : LP_SCREEN_USB_REQUIRED;
        case LP_LINK_ERROR: return LP_SCREEN_ERROR;
    }
    return LP_SCREEN_ERROR;
}

lp_ui_action_t lp_ui_action(lp_ui_screen_t screen, bool touch)
{
    if (!touch) return LP_ACTION_NONE;
    switch (screen) {
        case LP_SCREEN_READY:
        case LP_SCREEN_EXPIRED:
        case LP_SCREEN_FAILED: return LP_ACTION_PAIR;
        case LP_SCREEN_PAIRING: return LP_ACTION_CANCEL_PAIR;
        case LP_SCREEN_INFO: return LP_ACTION_BACK;
        case LP_SCREEN_STAGED: return LP_ACTION_RESTART;
        case LP_SCREEN_LANGUAGE:
        case LP_SCREEN_BOOT:
        case LP_SCREEN_SECURING:
        case LP_SCREEN_USB_OPEN:
        case LP_SCREEN_RECEIVING:
        case LP_SCREEN_VERIFYING:
        case LP_SCREEN_BOOTING: return LP_ACTION_NONE;
        default: return LP_ACTION_INFO;
    }
}

static const struct {
    lp_language_t id;
    char tag[3];
} languages[] = {
#include "languages.inc"
};

#define LANGUAGE_COUNT (sizeof(languages) / sizeof(languages[0]))

int lp_language_index(lp_language_t id)
{
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i)
        if (languages[i].id == id) return (int)i;
    return -1;
}

lp_language_t lp_language_at(unsigned index)
{
    return index < LANGUAGE_COUNT ? languages[index].id : LP_LANG_UNSET;
}

lp_language_t lp_language_decode(const uint8_t tag[2])
{
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i)
        if (tag[0] == languages[i].tag[0] && tag[1] == languages[i].tag[1])
            return languages[i].id;
    return LP_LANG_UNSET;
}

lp_ui_screen_t lp_ui_first_run(lp_ui_screen_t screen, bool needs_language)
{
    if (needs_language && (screen == LP_SCREEN_READY || screen == LP_SCREEN_WAITING ||
                           screen == LP_SCREEN_USB_REQUIRED)) return LP_SCREEN_LANGUAGE;
    return screen;
}

lp_ui_press_t lp_ui_key_poll(lp_ui_key_t *key, bool down, uint32_t now)
{
    if (down) {
        key->releasing = false;
        if (key->armed && !key->down) {
            key->down = true;
            key->since = now;
        }
        return LP_PRESS_NONE;
    }
    if (!key->releasing) {
        key->released = now;
        key->releasing = true;
    }
    if (now - key->released < 40) return LP_PRESS_NONE;
    key->armed = true;
    if (!key->down) return LP_PRESS_NONE;
    key->down = false;
    const uint32_t held = key->released - key->since;
    if (held < 40 || held > 5000) return LP_PRESS_NONE;
    return held >= 1000 ? LP_PRESS_LONG : LP_PRESS_SHORT;
}

bool lp_ui_key_menu(lp_ui_action_t action, lp_ui_press_t press)
{
    return (action == LP_ACTION_INFO && press != LP_PRESS_NONE) ||
           (action == LP_ACTION_PAIR && press == LP_PRESS_LONG);
}
