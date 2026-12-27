#include <assert.h>
#include <string.h>
#include "settings.h"
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define portMAX_DELAY 1
#define xSemaphoreCreateMutex() 1
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
typedef int SemaphoreHandle_t;
typedef int esp_timer_handle_t;
typedef int nvs_handle_t;
typedef int esp_err_t;
typedef struct {void (*callback)(void *); const char *name;} esp_timer_create_args_t;
#define esp_timer_create(a,b) ((void)(a), (void)(b), 0)
#define esp_timer_start_once(a,b) 0
#define esp_restart() assert(0)
static int commits, marker, erased;
static bool busy, failed, present, screen = true;
static uint8_t blob[9];
#if CONFIG_LP_FEATURE_STATUS_LIGHT
static uint8_t extended_blob[10];
static bool extended_present;
#endif
static int nvs_open(const char *name, int mode, int *h) {
    (void)mode; *h = strcmp(name, "lp-control") == 0 ? 1 : 2; return 0;
}
#define nvs_close(h) ((void)0)
#define nvs_erase_all(h) (++erased,0)
#define nvs_commit(h) (++commits,0)
static int nvs_erase_key(int h, const char *k) {
    assert(h==1);
#if CONFIG_LP_FEATURE_STATUS_LIGHT
    if (!strcmp(k,"prefs-v2")) { extended_present=false; return 0; }
#endif
    if (!strcmp(k,"reset")) marker=0; else present=false;
    return 0;
}
static int nvs_get_blob(int h, const char *k, void *b, size_t *n) {
#if CONFIG_LP_FEATURE_STATUS_LIGHT
    if (!strcmp(k,"prefs-v2")) {
        assert(h==1 && *n==sizeof(extended_blob));
        if(!extended_present) return 1;
        memcpy(b,extended_blob,*n); return 0;
    }
#endif
    assert(h==1 && !strcmp(k,"prefs-v1") && *n==sizeof(blob));
    if(!present) return 1;
    memcpy(b,blob,*n); return 0;
}
static int nvs_set_blob(int h, const char *k, const void *b, size_t n) {
#if CONFIG_LP_FEATURE_STATUS_LIGHT
    if (!strcmp(k,"prefs-v2")) {
        assert(h==1 && n==sizeof(extended_blob));
        if(failed) return 2;
        memcpy(extended_blob,b,n); extended_present=true; return 0;
    }
#endif
    assert(h==1 && !strcmp(k,"prefs-v1") && n==sizeof(blob));
    if(failed) return 2;
    memcpy(blob,b,n); present=true; return 0;
}
#define nvs_get_u8(h,k,v) (marker ? (*(v)=marker,0):1)
#define nvs_set_u8(h,k,v) (marker=(v),0)
bool lp_update_pending(void){return busy;}
bool lp_update_staged(void){return false;}
bool lp_update_reserve_restart(bool only){(void)only; return !busy;}
void lp_update_release_restart(void){}
void lp_settings_counts(uint32_t c[6]){for(int i=0;i<6;i++) c[i]=i+1;}
bool lp_access_init(bool factory) { (void)factory; return true; }
#include "settings.c"
bool lp_ui_has_display(void){return screen;}
bool lp_ui_has_backlight(void){return screen;}
bool lp_ui_has_touch(void){return screen;}
bool lp_ui_has_status_light(void){return screen && CONFIG_LP_FEATURE_STATUS_LIGHT;}
int lp_language_index(lp_language_t id){return id > 0 && id <= 7 ? id-1 : -1;}
int main(void){
    assert(lp_settings_init());
    uint8_t readback[40];
    lp_settings_rate(42);
    assert(lp_settings_write(touchSave,sizeof(touchSave)));
    assert(lp_settings_read(readback) && !memcmp(readback,touchRead,sizeof(readback)));
    assert(!lp_settings_write(touchSave,sizeof(touchSave))); // stale revision
    touchSave[3]=2;
    assert(lp_settings_write(touchSave,sizeof(touchSave)) && commits==1);
    for(unsigned i=0;i<sizeof(touchSave);++i){
        uint8_t old=touchSave[i]; touchSave[i]=255;
        assert(!lp_settings_write(touchSave,sizeof(touchSave))); touchSave[i]=old;
        assert(!lp_settings_write(touchSave,i));
    }
    screen=false;
    assert(lp_settings_read(readback) && readback[2]==28);
    assert(!lp_settings_write(touchSave,sizeof(touchSave)));
    screen=true;
    touchSave[7]=30; failed=true;
    assert(!lp_settings_write(touchSave,sizeof(touchSave)));
    assert(lp_settings_get().brightness==80 && lp_settings_get().revision==2);
    failed=false;
    state.brightness=10; assert(lp_settings_init() && lp_settings_get().brightness==80);
    busy=true; assert(!lp_settings_write(touchRestart,7)); assert(!lp_settings_command(3));
    busy=false; assert(lp_settings_write(touchRestart,7)); assert(!lp_settings_command(2));
    assert(!marker);
    restarting=false;
    touchSave[7]=80;
    for(unsigned i=0; i<3; ++i) {
        touchSave[3]=2+i;
        touchSave[8]=i==1 ? 30 : 0;
        touchSave[9]=i==0 ? 120 : 0;
        assert(lp_settings_write(touchSave,sizeof(touchSave)));
        state.dim=30; state.sleep=60;
        assert(lp_settings_init() && lp_settings_read(readback));
        assert(readback[3]==3+i && !memcmp(readback+7,touchSave+7,5));
    }
    assert(lp_settings_command(2) && marker==2);
    assert(lp_settings_init() && lp_settings_forgetting() && present && erased==1);
    assert(lp_settings_forgot() && !marker);
    restarting=false; assert(lp_settings_command(3) && marker==3);
    assert(lp_settings_init() && !present && erased==4 && lp_settings_forgetting());
    assert(lp_settings_forgot() && !marker);
}
