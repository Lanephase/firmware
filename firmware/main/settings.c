#include "settings.h"
#include "lp_access.h"
#include "lp_controls.h"
#include "sdkconfig.h"
#include "ui/ui.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lp_nvs.h"
#include "nvs.h"
#include <stdatomic.h>
#include <string.h>

// Never serialize the native C struct. NVS and GATT use the same five preference bytes.
static const char ns[] = LP_NVS_SETTINGS_NAMESPACE;
static lp_settings_t state = { .revision = 1, .brightness = LP_DEFAULT_BRIGHTNESS,
    .dim = LP_DEFAULT_DIM, .sleep = LP_DEFAULT_SLEEP, .automatic = true, .status_light = true };
static SemaphoreHandle_t lock;
static esp_timer_handle_t reboot;
static atomic_uint rate;
static uint8_t reset;
static bool ready, restarting;

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t capabilities(void)
{
    uint8_t flags = LP_SETTINGS_FLAGS;
    if (!lp_ui_has_display()) flags &= ~(LP_DISPLAY | LP_TOUCH);
    if (!lp_ui_has_touch()) flags &= ~LP_TOUCH;
    if (!(flags & LP_DISPLAY) || !lp_ui_has_backlight()) flags &= ~LP_BRIGHTNESS;
    if (!(flags & LP_BRIGHTNESS) || !(flags & LP_TOUCH)) flags &= ~LP_IDLE_TIMERS;
    if (lp_update_pending()) flags &= lp_update_staged() ? LP_RESTART : 0;
    return flags;
}

static void encode(uint8_t *out, lp_settings_t v)
{
    out[0] = v.brightness;
    out[1] = v.dim;
    out[2] = v.sleep;
    out[3] = v.language;
    out[4] = v.automatic;
}

static bool valid(lp_settings_t v)
{
#if CONFIG_LP_UI
    static const uint8_t brightness[] = LP_CHOICES_BRIGHTNESS;
    static const uint8_t dim[] = LP_CHOICES_DIM;
    static const uint8_t sleep[] = LP_CHOICES_SLEEP;
    return memchr(brightness, v.brightness, sizeof brightness) &&
           memchr(dim, v.dim, sizeof dim) && memchr(sleep, v.sleep, sizeof sleep) &&
           lp_language_index(v.language) >= 0;
#else
    (void)v;
    return false;
#endif
}

static lp_settings_t decode(const uint8_t *bytes, uint32_t revision)
{
    return (lp_settings_t){ .revision = revision, .brightness = bytes[0], .dim = bytes[1],
        .sleep = bytes[2], .language = bytes[3], .automatic = bytes[4] != 0, .status_light = true };
}

// The stored record: five preference bytes and the revision, then the status
// light byte on boards that have one. Builds without the light keep the
// original nine-byte record under its original key.
#if CONFIG_LP_FEATURE_STATUS_LIGHT
#define RECORD_KEY LP_NVS_SETTINGS_V2
#define RECORD_SIZE 10
#else
#define RECORD_KEY LP_NVS_SETTINGS_V1
#define RECORD_SIZE 9
#endif

// False on an NVS error. A missing, malformed or invalid record leaves *out alone.
static bool load(nvs_handle_t h, const char *key, size_t size, lp_settings_t *out)
{
    uint8_t bytes[10];
    size_t length = size;
    esp_err_t err = nvs_get_blob(h, key, bytes, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;
    if (err != ESP_OK) return false;
    if (length != size || bytes[4] > 1 || (size > 9 && bytes[9] > 1)) return true;
    lp_settings_t v = decode(bytes, get32(bytes + 5));
    if (size > 9) v.status_light = bytes[9] != 0;
    if (valid(v) && v.revision) *out = v;
    return true;
}

static void restart(void *arg)
{
    (void)arg;
    esp_restart();
}

static bool erase_namespace(const char *name)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(name, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;
    if (err != ESP_OK) return false;
    nvs_close(h);
    if (nvs_open(name, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

// Finish a reset before advertising. The marker survives power loss until the
// BLE host has removed the stored bonds. Never erase OTA, calibration or eFuses.
bool lp_settings_init(void)
{
    lock = xSemaphoreCreateMutex();
    esp_timer_create_args_t timer = { .callback = restart, .name = "lp-restart" };
    if (!lock || esp_timer_create(&timer, &reboot) != ESP_OK) return false;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_get_u8(h, LP_NVS_SETTINGS_RESET, &reset);
    bool ok = err == ESP_ERR_NVS_NOT_FOUND || (err == ESP_OK && (reset == 2 || reset == 3));
    if (ok && reset) ok = erase_namespace(LP_NVS_LOG_NAMESPACE);
    if (ok && reset == 3) {
        err = nvs_erase_key(h, LP_NVS_SETTINGS_V2);
        ok = err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
        err = nvs_erase_key(h, LP_NVS_SETTINGS_V1);
        ok = ok && (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(h) == ESP_OK &&
             erase_namespace(LP_NVS_LAB_NAMESPACE) && erase_namespace(LP_NVS_UI_NAMESPACE);
    }
    ok = ok && load(h, LP_NVS_SETTINGS_V1, 9, &state);
#if CONFIG_LP_FEATURE_STATUS_LIGHT
    // The full record shares the revision of the legacy characteristic. The
    // newer of the two wins. An older full record still supplies the light.
    lp_settings_t full = { .revision = 0 };
    ok = ok && load(h, LP_NVS_SETTINGS_V2, 10, &full);
    if (full.revision) {
        if (state.revision == 1 || full.revision - state.revision < UINT32_C(0x80000000))
            state = full;
        else state.status_light = full.status_light;
    }
#endif
    nvs_close(h);
    ready = ok && lp_access_init(reset == 3);
    return ready;
}

bool lp_settings_forgetting(void) { return reset != 0; }

bool lp_settings_forgot(void)
{
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_erase_key(h, LP_NVS_SETTINGS_RESET) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) reset = 0;
    return ok;
}

lp_settings_t lp_settings_get(void)
{
    if (!ready) return state;
    xSemaphoreTake(lock, portMAX_DELAY);
    lp_settings_t result = state;
    xSemaphoreGive(lock);
    return result;
}

static bool set_preferences(lp_settings_t v, bool update_light)
{
    if (!ready || !(capabilities() & LP_DISPLAY) || !valid(v)) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    uint8_t flags = capabilities();
    bool ok = !restarting && (flags & LP_DISPLAY) && v.revision == state.revision &&
              (!update_light || lp_ui_has_status_light()) &&
              ((flags & LP_BRIGHTNESS) || v.brightness == state.brightness) &&
              ((flags & LP_IDLE_TIMERS) || (v.dim == state.dim && v.sleep == state.sleep));
    if (!update_light) v.status_light = state.status_light;
    uint8_t bytes[RECORD_SIZE];
    uint8_t previous[5];
    encode(bytes, v);
    if (RECORD_SIZE > 9) bytes[RECORD_SIZE - 1] = v.status_light;
    encode(previous, state);
    if (ok && (memcmp(bytes, previous, 5) != 0 || v.status_light != state.status_light)) {
        v.revision = v.revision == UINT32_MAX ? 1 : v.revision + 1;
        put32(bytes + 5, v.revision);
        nvs_handle_t h;
        ok = nvs_open(ns, NVS_READWRITE, &h) == ESP_OK;
        if (ok) {
            ok = nvs_set_blob(h, RECORD_KEY, bytes, sizeof(bytes)) == ESP_OK && nvs_commit(h) == ESP_OK;
            nvs_close(h);
        }
        if (ok) state = v;
    }
    xSemaphoreGive(lock);
    return ok;
}

bool lp_settings_set(lp_settings_t v) { return set_preferences(v, false); }

static bool command_at(uint8_t command, uint32_t revision)
{
    if (!ready || command < 1 || command > 3 || !(capabilities() & (2u << command))) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = !restarting && revision == state.revision && lp_update_reserve_restart(command == 1);
    if (ok) {
        if (command != 1) {
            nvs_handle_t h;
            ok = nvs_open(ns, NVS_READWRITE, &h) == ESP_OK;
            if (ok) {
                ok = nvs_set_u8(h, LP_NVS_SETTINGS_RESET, command) == ESP_OK && nvs_commit(h) == ESP_OK;
                nvs_close(h);
            }
        }
        if (ok) {
            restarting = true;
            // Allow time for the ATT write response before disconnecting.
            if (esp_timer_start_once(reboot, 500000) != ESP_OK) esp_restart();
        } else lp_update_release_restart();
    }
    xSemaphoreGive(lock);
    return ok;
}

bool lp_settings_command(uint8_t command)
{
    return command_at(command, lp_settings_get().revision);
}

void lp_settings_rate(uint32_t pps) { atomic_store(&rate, pps); }

static bool read_preferences(uint8_t *out, bool extended)
{
    if (!ready || !LP_SETTINGS_BOARD) return false;
    lp_settings_t v = lp_settings_get();
    out[0] = LP_SETTINGS_VERSION;
    out[1] = LP_SETTINGS_BOARD;
    out[2] = capabilities();
    put32(out + 3, v.revision);
    encode(out + 7, v);
    put32(out + 12, atomic_load(&rate));
    uint32_t counts[6];
    lp_settings_counts(counts);
    for (unsigned i = 0; i < 6; ++i) put32(out + 16 + 4 * i, counts[i]);
    if (extended) {
        const bool available = lp_ui_has_status_light() && (out[2] & LP_DISPLAY);
        out[0] = LP_SETTINGS_EXTENSION_VERSION;
        out[40] = available ? LP_SETTINGS_FEATURE_STATUS_LIGHT : 0;
        out[41] = available && v.status_light;
    }
    return true;
}

bool lp_settings_read(uint8_t out[LP_SETTINGS_SIZE]) { return read_preferences(out, false); }

bool lp_settings_read_extension(uint8_t out[LP_SETTINGS_EXTENSION_READ_SIZE])
{
    return read_preferences(out, true);
}

bool lp_settings_write(const uint8_t *bytes, size_t length)
{
    if (!ready || !LP_SETTINGS_BOARD || length < 7 || bytes[0] != LP_SETTINGS_VERSION ||
        bytes[1] != LP_SETTINGS_BOARD) return false;
    uint32_t revision = get32(bytes + 3);
    if (bytes[2] == 0)
        return length == 12 && bytes[11] <= 1 && lp_settings_set(decode(bytes + 7, revision));
    return length == 7 && command_at(bytes[2], revision);
}

bool lp_settings_write_extension(const uint8_t *bytes, size_t length)
{
    if (!ready || !LP_SETTINGS_BOARD || length < 7 || bytes[0] != LP_SETTINGS_EXTENSION_VERSION ||
        bytes[1] != LP_SETTINGS_BOARD) return false;
    uint32_t revision = get32(bytes + 3);
    if (bytes[2] != 0) return length == 7 && command_at(bytes[2], revision);
    if (length != LP_SETTINGS_EXTENSION_WRITE_SIZE || bytes[11] > 1 || bytes[12] > 1) return false;
    lp_settings_t value = decode(bytes + 7, revision);
    value.status_light = bytes[12] != 0;
    const bool available = lp_ui_has_status_light();
    return (available || !value.status_light) && set_preferences(value, available);
}
