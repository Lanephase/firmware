#pragma once
#include "esp_err.h"
#include <stdint.h>

#define LP_CCA_RECORD_SIZE 46
void lp_usb_cca_report(const uint8_t record[LP_CCA_RECORD_SIZE]);

esp_err_t lp_cca_start(void);
