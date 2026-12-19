#pragma once
/* Wi-Fi capture and raw TX, see radio.c. */
#include "esp_err.h"

/* Create the TX queue and worker. */
esp_err_t lp_radio_init(void);
/* Start Wi-Fi in promiscuous mode on the configured ITS-G5 channel. */
esp_err_t lp_radio_start(void);
