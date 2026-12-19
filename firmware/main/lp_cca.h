#pragma once
#include "esp_err.h"
#include <stdint.h>

#include "ctg1.h"

/* COBS adds one code byte to the 44 decoded bytes, plus the zero delimiter. */
#define LP_CCA_RECORD_SIZE (CTG1_CCA_PROBE_HEADER + 4 + 2)
void lp_usb_cca_report(const uint8_t record[LP_CCA_RECORD_SIZE]);

esp_err_t lp_cca_start(void);
