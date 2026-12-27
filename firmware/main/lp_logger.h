#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    bool recording, sd, flash, clock_valid, ram;
    uint32_t packets, bytes, drops, free_kib, elapsed_s;
    uint8_t hour, minute;
} lp_logger_ui_t;
bool lp_logger_ui(lp_logger_ui_t *out);
bool lp_logger_toggle(void);
void lp_logger_init(void);
void lp_logger_capture(const uint8_t *frame, size_t length, int8_t rssi);
bool lp_logger_request(uint32_t epoch, const uint8_t *request, size_t length);
size_t lp_logger_reply(uint32_t epoch, uint8_t *out);
#define LP_LOG_REPLY_MAX 480
void lp_logger_usb_read(const uint8_t request[24]);
