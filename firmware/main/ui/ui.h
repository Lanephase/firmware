#pragma once
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "model.h"

#if CONFIG_LP_UI
void lp_ui_start(void);
bool lp_ui_needs_language(void);
bool lp_ui_has_display(void);
bool lp_ui_has_touch(void);
bool lp_ui_has_input(void);
bool lp_ui_has_backlight(void);
bool lp_ui_has_status_light(void);
void lp_ui_pairing_changed(lp_ui_pairing_t state);
void lp_ui_packets(uint32_t packets_per_second);
void lp_ui_update(lp_ui_ota_t state, uint32_t received, uint32_t total);
void lp_ui_track_ota(uint8_t subtype);
void lp_ui_check_ota(void);
void lp_ui_confirm_ota(void);
#else
static inline bool lp_ui_needs_language(void) { return false; }
static inline void lp_ui_start(void) {}
static inline bool lp_ui_has_display(void) { return false; }
static inline bool lp_ui_has_backlight(void) { return false; }
static inline bool lp_ui_has_status_light(void) { return false; }
static inline bool lp_ui_has_input(void) { return false; }
static inline bool lp_ui_has_touch(void) { return false; }
static inline void lp_ui_pairing_changed(lp_ui_pairing_t state) { (void)state; }
static inline void lp_ui_packets(uint32_t pps) { (void)pps; }
static inline void lp_ui_update(lp_ui_ota_t state, uint32_t received, uint32_t total)
{ (void)state; (void)received; (void)total; }
static inline void lp_ui_track_ota(uint8_t subtype) { (void)subtype; }
static inline void lp_ui_check_ota(void) {}
static inline void lp_ui_confirm_ota(void) {}
#endif
