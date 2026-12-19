#include <assert.h>
#include <stdint.h>
#include "lp_cca_profile.h"
#include "lp_cca_calibration.h"
int main(void) {
    uint8_t device[6] = {2, 0, 0, 0, 0, 1};
    uint32_t counts[2] = {200, 100};
    uint32_t busy = UINT32_MAX;
    assert(lp_cca_calibrate(device, 100000, 0, 1, counts, &busy));
    assert(busy >= 1 && busy <= 3); /* Residual margin and floating-point rounding. */
    busy = UINT32_MAX;
    assert(!lp_cca_calibrate(device, 102001, 0, 1, counts, &busy));
    assert(!lp_cca_calibrate(device, 100000, 1, 1, counts, &busy));
    counts[0]--;
    assert(!lp_cca_calibrate(device, 100000, 0, 1, counts, &busy));
    counts[0]++;
    device[5]++;
    assert(!lp_cca_calibrate(device, 100000, 0, 1, counts, &busy));
    assert(busy == UINT32_MAX);
}
