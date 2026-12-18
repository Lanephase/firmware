#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

_Static_assert(CONFIG_LP_RX_FREQUENCY_MHZ == LP_CCA_MHZ, "Wrong calibration channel");
_Static_assert(CONFIG_LP_CCA_WINDOW == LP_CCA_TICKS, "Wrong calibration window");

/* Include the generated profile first. A rejected observation has no value. */
static inline bool lp_cca_calibrate(const uint8_t device[6], int64_t interval,
                                    uint32_t before, uint32_t after,
                                    const uint32_t counts[2], uint32_t *busy) {
    if (interval < 98000 || interval > 102000 || before != 1 - LP_CCA_DONE ||
        after != LP_CCA_DONE || memcmp(device, lp_cca_device, 6) != 0) {
        return false;
    }
    const uint32_t raw = counts[LP_CCA_CHANNEL];
    if (raw < LP_CCA_MIN || raw > LP_CCA_MAX) return false;
    const double estimate = raw * LP_CCA_GAIN + LP_CCA_OFFSET;
    if (!(estimate >= -5000 && estimate <= 105000)) return false;
    const double upper = estimate + LP_CCA_MARGIN;
    if (upper >= 100000) *busy = 100000;
    else if (upper <= 0) *busy = 0;
    else {
        const uint32_t floor = (uint32_t)upper;
        *busy = floor + (upper > floor);
    }
    return true;
}
