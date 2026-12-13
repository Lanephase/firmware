#pragma once
#include "platform.h"
#include <string.h>

/* NimBLE host task only. Never block the host when the input pool is full.
 * A dropped chunk ending at a delimiter already establishes a new boundary. */
static inline bool cits_ble_ingest(bool *discard, const uint8_t *bytes, size_t len,
                                   uint32_t epoch)
{
    if (!len) return true;
    if (*discard) {
        const uint8_t *end = memchr(bytes, 0, len);
        if (!end) return false;
        const size_t used = (size_t)(end - bytes) + 1;
        bytes += used;
        len -= used;
        *discard = false;
    }
    if (!len || cits_rs_input(bytes, len, false, epoch)) return true;
    *discard = bytes[len - 1] != 0;
    cits_rs_ble_gap();
    return false;
}
