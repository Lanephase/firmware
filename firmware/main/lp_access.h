#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool lp_access_init(bool factory_reset);
bool lp_access_ble_allowed(uint32_t epoch);
bool lp_access_local_allowed(void);
bool lp_access_usb_enroll(void);
void lp_access_ble_status(uint32_t epoch, uint8_t out[4]);
bool lp_access_ble(uint32_t epoch, const uint8_t *p, size_t n);
bool lp_usb_suffix(uint8_t out[2]);
void lp_access_usb(const uint8_t *request, uint8_t *response);
bool lp_access_local_unlock(const uint8_t pin[6]);
void lp_access_local_lock(void);
bool lp_access_usb_enabled(void);
bool lp_access_local_toggle(void);
