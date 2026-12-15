#pragma once
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "model.h"

#if CONFIG_CITS_UI
void cits_ui_start(void);
bool cits_ui_needs_language(void);
void cits_ui_set_language(cits_language_t language);
bool cits_ui_has_display(void);
bool cits_ui_has_touch(void);
void cits_ui_pairing_changed(cits_ui_pairing_t state);
void cits_ui_packets(uint32_t packets_per_second);
void cits_ui_update(cits_ui_ota_t state, uint32_t received, uint32_t total);
void cits_ui_track_ota(uint8_t subtype);
void cits_ui_check_ota(void);
void cits_ui_confirm_ota(void);
#else
static inline bool cits_ui_needs_language(void) { return false; }
static inline void cits_ui_start(void) {}
static inline bool cits_ui_has_display(void) { return false; }
static inline bool cits_ui_has_touch(void) { return false; }
static inline void cits_ui_pairing_changed(cits_ui_pairing_t state) { (void)state; }
static inline void cits_ui_packets(uint32_t pps) { (void)pps; }
static inline void cits_ui_update(cits_ui_ota_t state, uint32_t received, uint32_t total)
{ (void)state; (void)received; (void)total; }
static inline void cits_ui_track_ota(uint8_t subtype) { (void)subtype; }
static inline void cits_ui_check_ota(void) {}
static inline void cits_ui_confirm_ota(void) {}
#endif
