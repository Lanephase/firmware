#pragma once
/* USB Serial/JTAG transport, see usb_link.c. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "platform.h"

esp_err_t lp_usb_install(void);
esp_err_t lp_usb_start(void);
/* Queue one encoded record. True when queued or when no host is connected. */
bool lp_usb_emit(const uint8_t *data, size_t len, bool control);
bool lp_usb_connected(void);
void lp_usb_stats(lp_platform_stats_t *out);
