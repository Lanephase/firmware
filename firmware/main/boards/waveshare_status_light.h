#pragma once

#include <stdint.h>
#include "esp_err.h"

esp_err_t lp_waveshare_light_init(void);
void lp_waveshare_light_set(uint32_t rgb);
