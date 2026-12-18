#pragma once

#include "model.h"

/* Deliberately dim, fixed colours. The screen still supplies status text. */
static inline uint32_t lp_status_light(lp_ui_screen_t screen, bool sleeping) {
    if (sleeping) return 0;
    switch (screen) {
        case LP_SCREEN_EXPIRED:
        case LP_SCREEN_FAILED:
        case LP_SCREEN_ERROR:
        case LP_SCREEN_REJECTED:
        case LP_SCREEN_INTERRUPTED:
        case LP_SCREEN_ROLLBACK:
            return 0x160000; // red
        case LP_SCREEN_RECEIVING:
        case LP_SCREEN_VERIFYING:
        case LP_SCREEN_STAGED:
        case LP_SCREEN_BOOTING:
            return 0x160800; // amber
        case LP_SCREEN_PAIRING:
        case LP_SCREEN_SECURING:
            return 0x100010; // violet
        case LP_SCREEN_CONNECTED:
            return 0x001400; // green, linked with receive activity
        case LP_SCREEN_NO_DATA:
            return 0x000909; // cyan, link up while waiting for packets
        case LP_SCREEN_BOOT:
            return 0;
        default:
            return 0x00000a; // blue, ready or waiting
    }
}
