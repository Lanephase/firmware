#pragma once
#include "lp_logger.h"
typedef struct {
    uint32_t id, size;
} lp_file_t;
typedef struct {
    uint32_t owner;
    uint8_t flags, segment_mib, segments, stop_full;
    uint16_t minutes;
} lp_policy_t;
enum { BUFFER_OFFLINE = 1, AUTO_SD = 2, ROTATE = 4 };
void store_init(lp_policy_t policy);
void store_policy(lp_policy_t policy);
bool store_start(int64_t now, int64_t utc);
bool store_start_ram(int64_t now, int64_t utc);
bool store_ram_active(void);
bool store_ram_manual(void);
uint32_t store_ram_used(void);
bool store_stop(void);
void store_tick(int64_t now, bool connected);
void store_capture(int64_t now, const uint8_t *frame, size_t length, int8_t rssi, uint32_t dropped,
                   int64_t utc);
lp_logger_ui_t store_status(void);
lp_file_t store_file(unsigned index);
bool store_read(uint32_t id, uint32_t offset, void *out, size_t length);
bool store_delete(uint32_t id);
bool store_failed(void);
uint32_t store_buffer_capacity(void);
