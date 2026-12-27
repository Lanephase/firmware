// Policy test only. The PSA and signature backends are replaced by test doubles.
#include "vectors.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef int nvs_handle_t, esp_err_t, SemaphoreHandle_t;
#define NVS_READWRITE 1
#define ESP_ERR_NVS_NOT_FOUND 1
#define ESP_OK 0
#define ESP_MAC_BT 1
#define xSemaphoreCreateMutex() 1
#define xSemaphoreTake(a, b) 1
#define xSemaphoreGive(a) ((void)0)
static int64_t now;
#define esp_timer_get_time() now
static int seed;
#define esp_fill_random(b, n) memset(b, ++seed, n)
#define esp_read_mac(mac, kind) (memset(mac, 1, 6), 0)
static uint8_t persisted[256];
static size_t stored;
#define nvs_open(ns, mode, h) 0
#define nvs_close(h) ((void)0)
#define nvs_commit(h) 0
#define nvs_set_blob(h, k, p, n) (stored = (n), memcpy(persisted, p, n), 0)
#define nvs_get_blob(h, k, p, n)                                                                             \
    (stored ? (memcpy(p, persisted, stored), *(n) = stored, 0) : ESP_ERR_NVS_NOT_FOUND)
#define PSA_SUCCESS 0
#define psa_crypto_init() 0
typedef uint8_t psa_key_derivation_operation_t[32];
#define PSA_KEY_DERIVATION_OPERATION_INIT {0}
#define psa_key_derivation_setup(a, b) 0
#define psa_key_derivation_input_integer(a, b, c) 0
#define psa_key_derivation_input_bytes(a, b, p, n) (memcpy(a, p, n), 0)
#define psa_key_derivation_output_bytes(a, p, n) (memcpy(p, a, n), 0)
#define psa_key_derivation_abort(a) ((void)0)
#include "../../main/lp_access.c"
bool lp_license_verify(const uint8_t point[65], const uint8_t *m, size_t n, const uint8_t sig[64]) {
    return point[0] == 4 && n == 121 && sig[0] == 42;
}
bool lp_settings_write(const uint8_t *p, size_t n) { return n == 12; }
bool lp_settings_write_extension(const uint8_t *p, size_t n) { return n == 13; }
bool lp_settings_read_extension(uint8_t p[42]) {
    p[0] = 2;
    return true;
}
static uint8_t req[185] = {1}, res[84];
static void start(int op) {
    req[1] = 0;
    lp_access_usb(req, res);
    assert(!res[2] && !res[40]);
    memcpy(req + 2, res + 6, 32);
    req[1] = op;
}
int main(void) {
    assert(lp_access_init(false));
    uint8_t state[4];
    lp_access_ble_status(1, state);
    assert(!memcmp(state, defaults, 4) && lp_access_usb_enroll());
    req[34] = 4;
    start(1);
    lp_access_usb(req, res);
    assert(res[2] == 1);
    req[121] = 42;
    start(1);
    lp_access_usb(req, res);
    assert(!res[2] && res[3] == 5 && res[40] == 2);
    assert(!lp_access_usb_enroll());
    lp_access_usb(req, res);
    assert(res[2] == 1 && !res[40]);
    start(2);
    now += 15000000;
    lp_access_usb(req, res);
    assert(res[2] == 1);
    start(1);
    req[35] = 1;
    lp_access_usb(req, res);
    assert(res[2] == 1);
    req[35] = 0;
    assert(lp_access_ble(1, setPIN, 8));
    assert(!lp_access_local_allowed() && !lp_access_usb_enroll());
    assert(!lp_access_ble(1, setPIN, 8));
    memcpy(req + 99, "999999", 6);
    for (int i = 0; i < 3; i++) {
        start(2);
        lp_access_usb(req, res);
        assert(res[2] == 2 && !res[40]);
    }
    assert(lp_access_init(false));
    lp_access_ble_status(1, state);
    assert(!memcmp(state, locked, 4));
    assert(!lp_access_local_unlock(setPIN + 2));
    now += 8000000;
    assert(lp_access_local_unlock(setPIN + 2) && lp_access_local_allowed());
    assert(!lp_access_ble_allowed(1));
    uint8_t unlock[8] = {1};
    memcpy(unlock + 2, setPIN + 2, 6);
    assert(lp_access_ble(1, unlock, 8));
    assert(lp_access_ble_allowed(1) && !lp_access_ble_allowed(2));
    now += 60000000;
    assert(!lp_access_ble_allowed(1) && !lp_access_local_allowed());
    start(4);
    memcpy(req + 99, setPIN + 2, 6);
    req[105] = 0;
    lp_access_usb(req, res);
    assert(!res[2] && !res[3] && !lp_access_usb_enabled());
    req[1] = 0;
    lp_access_usb(req, res);
    assert(res[2] == 1);
    assert(lp_access_local_toggle());
    lp_access_ble_status(2, state);
    assert(!memcmp(state, defaults, 4));
    assert(lp_access_ble(2, setPIN, 8) && lp_access_init(true));
    assert(lp_access_usb_enroll());
}
