#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// The serialized radio worker and the callback hold the same lock.
// A reader never dereferences an IDF buffer after the callback returns.
typedef struct {
    uint8_t header[24];
    bool armed;
    int64_t start_us;
    int64_t deadline_us;
    uint16_t result;
} lp_tx_observation_t;

static inline void lp_tx_arm(lp_tx_observation_t *slot, const uint8_t *frame,
                             int64_t now_us, bool registered) {
    memcpy(slot->header, frame, sizeof(slot->header));
    slot->result = 0;
    slot->start_us = now_us;
    slot->deadline_us = INT64_MAX;
    slot->armed = registered;
}

static inline void lp_tx_observe(lp_tx_observation_t *slot, const uint8_t *header,
                                 const uint8_t *destination, const uint8_t *source,
                                 int64_t now_us, uint8_t code) {
    if (!slot->armed || !header || !destination || !source || now_us < slot->start_us ||
        now_us >= slot->deadline_us || header[0] != 8 || (header[1] & 3) ||
        memcmp(slot->header + 4, destination, 6) ||
        memcmp(slot->header + 10, source, 6) ||
        memcmp(slot->header + 4, header + 4, 20)) return;
    // The driver can change duration and the retry bit. Neither is an ID.
    int64_t elapsed = (now_us - slot->start_us) / 1000;
    slot->result = code == 2 || code == 3
        ? (uint16_t)(((elapsed < 255 ? elapsed : 255) << 8) | code) : 1;
    slot->armed = false;
}

static inline uint16_t lp_tx_poll(lp_tx_observation_t *slot, int64_t now_us, bool admitted) {
    if (!admitted) {
        slot->armed = false;
        return 0;
    }
    if (slot->deadline_us == INT64_MAX) slot->deadline_us = now_us + 30000;
    if (now_us >= slot->deadline_us) slot->armed = false;
    return slot->armed ? 0 : (slot->result ? slot->result : 1);
}
