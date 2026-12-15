#include "model.h"

uint32_t cits_ui_seconds_left(uint32_t now_ms, uint32_t deadline_ms)
{
    uint32_t remaining = deadline_ms - now_ms;
    return remaining <= INT32_MAX ? (remaining + 999u) / 1000u : 0;
}

uint8_t cits_ui_progress(uint32_t received, uint32_t total)
{
    if (!total) return 0;
    return received >= total ? 100 : (uint8_t)(((uint64_t)received * 100) / total);
}

cits_ui_screen_t cits_ui_screen(const cits_ui_state_t *s, bool details, uint32_t now_ms)
{
    switch (s->ota) {
        case CITS_OTA_RECEIVING: return CITS_SCREEN_RECEIVING;
        case CITS_OTA_VERIFYING: return CITS_SCREEN_VERIFYING;
        case CITS_OTA_STAGED: return CITS_SCREEN_STAGED;
        case CITS_OTA_BOOTING: return CITS_SCREEN_BOOTING;
        default: break;
    }
    if (details) return CITS_SCREEN_INFO;
    switch (s->ota) {
        case CITS_OTA_REJECTED: return CITS_SCREEN_REJECTED;
        case CITS_OTA_INTERRUPTED: return CITS_SCREEN_INTERRUPTED;
        case CITS_OTA_ROLLBACK: return CITS_SCREEN_ROLLBACK;
        default: break;
    }
    switch (s->pairing.link) {
        case CITS_LINK_BOOT: return CITS_SCREEN_BOOT;
        case CITS_LINK_READY: return CITS_SCREEN_READY;
        case CITS_LINK_WAITING: return CITS_SCREEN_WAITING;
        case CITS_LINK_PAIRING:
            if (!cits_ui_seconds_left(now_ms, s->pairing.deadline_ms)) return CITS_SCREEN_EXPIRED;
            return s->pairing.code_visible ? CITS_SCREEN_PAIRING : CITS_SCREEN_SECURING;
        case CITS_LINK_SECURING: return CITS_SCREEN_SECURING;
        case CITS_LINK_CONNECTED: return s->packets_per_second ? CITS_SCREEN_CONNECTED : CITS_SCREEN_NO_DATA;
        case CITS_LINK_EXPIRED: return CITS_SCREEN_EXPIRED;
        case CITS_LINK_FAILED: return CITS_SCREEN_FAILED;
        case CITS_LINK_USB_REQUIRED: return CITS_SCREEN_USB_REQUIRED;
        case CITS_LINK_USB_OPEN:
            return cits_ui_seconds_left(now_ms, s->pairing.deadline_ms) ?
                   CITS_SCREEN_USB_OPEN : CITS_SCREEN_USB_REQUIRED;
        case CITS_LINK_ERROR: return CITS_SCREEN_ERROR;
    }
    return CITS_SCREEN_ERROR;
}

cits_ui_action_t cits_ui_action(cits_ui_screen_t screen, bool touch)
{
    if (!touch) return CITS_ACTION_NONE;
    switch (screen) {
        case CITS_SCREEN_READY:
        case CITS_SCREEN_EXPIRED:
        case CITS_SCREEN_FAILED: return CITS_ACTION_PAIR;
        case CITS_SCREEN_PAIRING: return CITS_ACTION_CANCEL_PAIR;
        case CITS_SCREEN_INFO: return CITS_ACTION_BACK;
        case CITS_SCREEN_STAGED: return CITS_ACTION_RESTART;
        case CITS_SCREEN_LANGUAGE:
        case CITS_SCREEN_BOOT:
        case CITS_SCREEN_SECURING:
        case CITS_SCREEN_USB_OPEN:
        case CITS_SCREEN_RECEIVING:
        case CITS_SCREEN_VERIFYING:
        case CITS_SCREEN_BOOTING: return CITS_ACTION_NONE;
        default: return CITS_ACTION_INFO;
    }
}

static const struct {
    cits_language_t id;
    char tag[3];
} languages[] = {
#include "languages.inc"
};

#define LANGUAGE_COUNT (sizeof(languages) / sizeof(languages[0]))

int cits_language_index(cits_language_t id)
{
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i)
        if (languages[i].id == id) return (int)i;
    return -1;
}

cits_language_t cits_language_at(unsigned index)
{
    return index < LANGUAGE_COUNT ? languages[index].id : CITS_LANG_UNSET;
}

cits_language_t cits_language_decode(const uint8_t tag[2])
{
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i)
        if (tag[0] == languages[i].tag[0] && tag[1] == languages[i].tag[1])
            return languages[i].id;
    return CITS_LANG_UNSET;
}

cits_ui_screen_t cits_ui_first_run(cits_ui_screen_t screen, bool needs_language)
{
    if (needs_language && (screen == CITS_SCREEN_READY || screen == CITS_SCREEN_WAITING ||
                           screen == CITS_SCREEN_USB_REQUIRED)) return CITS_SCREEN_LANGUAGE;
    return screen;
}
