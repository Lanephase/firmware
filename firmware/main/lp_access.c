// Access policy is separate from Bluetooth ownership. A USB client must prove
// possession of its own signing key on every operation, even after reconnect.
#include "lp_access.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "license.h"
#include "lp_nvs.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "settings.h"
#include <string.h>

typedef struct {
    uint8_t version, usb, pin, failures, client[65], salt[16], verifier[32];
} policy_t;
static policy_t policy;
static SemaphoreHandle_t access_lock;
static bool ready, unlocked;
static uint32_t unlock_epoch;
static int64_t until, retry, expires, local_until;
static uint8_t challenge[32];

static bool save(policy_t next) {
    nvs_handle_t h;
    if (nvs_open(LP_NVS_ACCESS_NAMESPACE, NVS_READWRITE, &h))
        return false;
    bool ok = !nvs_set_blob(h, LP_NVS_ACCESS_RECORD, &next, sizeof next) && !nvs_commit(h);
    nvs_close(h);
    if (ok)
        policy = next;
    return ok;
}
static unsigned delay_seconds(unsigned failures) {
    return failures < 3 ? 0 : (1u << (failures > 9 ? 9 : failures));
}
bool lp_access_init(bool reset) {
    ready = unlocked = false;
    until = expires = local_until = 0;
    access_lock = xSemaphoreCreateMutex();
    if (!access_lock)
        return false;
    nvs_handle_t h;
    if (nvs_open(LP_NVS_ACCESS_NAMESPACE, NVS_READWRITE, &h))
        return false;
    size_t n = sizeof policy;
    esp_err_t err = nvs_get_blob(h, LP_NVS_ACCESS_RECORD, &policy, &n);
    nvs_close(h);
    if (reset || err == ESP_ERR_NVS_NOT_FOUND)
        ready = save((policy_t){.version = 1, .usb = 1});
    else
        ready = !err && n == sizeof policy && policy.version == 1 && policy.pin <= 1 && policy.usb <= 1 &&
                (!policy.client[0] || policy.client[0] == 4);
    retry = esp_timer_get_time() + delay_seconds(policy.failures) * 1000000LL;
    return ready;
}
static bool digits(const uint8_t *p) {
    for (unsigned i = 0; i < 6; i++)
        if (p[i] < '0' || p[i] > '9')
            return false;
    return true;
}
static bool derive(const uint8_t *pin, const uint8_t *salt, uint8_t *out) {
    if (!digits(pin) || psa_crypto_init() != PSA_SUCCESS)
        return false;
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    bool ok = psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256)) == PSA_SUCCESS &&
              psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, 10000) == PSA_SUCCESS &&
              psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, 16) == PSA_SUCCESS &&
              psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD, pin, 6) == PSA_SUCCESS &&
              psa_key_derivation_output_bytes(&op, out, 32) == PSA_SUCCESS;
    psa_key_derivation_abort(&op);
    return ok;
}
static bool verify_pin(const uint8_t *pin) {
    if (!policy.pin)
        return true;
    if (esp_timer_get_time() < retry)
        return false;
    uint8_t hash[32];
    if (!derive(pin, policy.salt, hash))
        return false;
    volatile uint8_t diff = 0;
    for (unsigned i = 0; i < 32; i++)
        diff |= hash[i] ^ policy.verifier[i];
    policy_t next = policy;
    if (!diff) {
        next.failures = 0;
        return !policy.failures || save(next);
    }
    if (next.failures < 9)
        next.failures++;
    retry = esp_timer_get_time() + delay_seconds(next.failures) * 1000000LL;
    if (next.failures != policy.failures && !save(next))
        ready = false;
    return false;
}
static bool allowed(uint32_t epoch) {
    return ready && (!policy.pin || (unlocked && unlock_epoch == epoch && esp_timer_get_time() < until));
}
bool lp_access_ble_allowed(uint32_t epoch) {
    if (!access_lock || !xSemaphoreTake(access_lock, 0))
        return false;
    bool ok = allowed(epoch);
    xSemaphoreGive(access_lock);
    return ok;
}
bool lp_access_local_allowed(void) {
    if (!access_lock || !xSemaphoreTake(access_lock, portMAX_DELAY))
        return false;
    bool ok = ready && (!policy.pin || esp_timer_get_time() < local_until);
    xSemaphoreGive(access_lock);
    return ok;
}
bool lp_access_usb_enroll(void) {
    if (!access_lock || !xSemaphoreTake(access_lock, 0))
        return false;
    bool ok = ready && policy.usb && !policy.pin && !policy.client[0];
    xSemaphoreGive(access_lock);
    return ok;
}
static uint8_t flags(void) { return policy.usb | (policy.pin << 1) | ((policy.client[0] != 0) << 2); }
static uint16_t remaining(void) {
    int64_t us = retry - esp_timer_get_time();
    return us > 0 ? (us + 999999) / 1000000 : 0;
}
void lp_access_ble_status(uint32_t epoch, uint8_t out[4]) {
    xSemaphoreTake(access_lock, portMAX_DELAY);
    uint16_t secs = remaining();
    out[0] = 1;
    out[1] = flags() | (allowed(epoch) << 3);
    out[2] = secs;
    out[3] = secs >> 8;
    xSemaphoreGive(access_lock);
}
// Flags: USB, PIN, forget USB, replace PIN. Never store decimal PINs.
static bool change(uint8_t bits, const uint8_t *pin) {
    if (bits > 15 || ((bits & 8) && !(bits & 2)))
        return false;
    policy_t next = policy;
    next.usb = bits & 1;
    next.pin = (bits >> 1) & 1;
    if (!next.usb || (bits & 4))
        memset(next.client, 0, sizeof next.client);
    if (!next.pin) {
        memset(next.verifier, 0, sizeof next.verifier);
        memset(next.salt, 0, sizeof next.salt);
    } else if (bits & 8) {
        esp_fill_random(next.salt, 16);
        if (!derive(pin, next.salt, next.verifier))
            return false;
    } else if (!policy.pin)
        return false;
    next.failures = 0;
    if (!save(next))
        return false;
    retry = 0;
    local_until = 0;
    unlocked = false;
    expires = 0;
    return true;
}
bool lp_access_ble(uint32_t epoch, const uint8_t *p, size_t n) {
    if (n != 8 || !access_lock || !xSemaphoreTake(access_lock, 0))
        return false;
    bool ok = false;
    if (ready && p[0] == 1 && policy.pin && verify_pin(p + 2)) {
        unlocked = ok = true;
        unlock_epoch = epoch;
        until = esp_timer_get_time() + 60000000;
    } else if (p[0] == 2 && allowed(epoch))
        ok = change(p[1], p + 2);
    else if (p[0] == 3) {
        unlocked = false;
        ok = true;
    }
    xSemaphoreGive(access_lock);
    return ok;
}

bool lp_usb_suffix(uint8_t out[2]) {
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_BT) != ESP_OK)
        return false;
    memcpy(out, mac + 4, 2);
    return true;
}

void lp_access_usb(const uint8_t *p, uint8_t *out) {
    // v1, operation, nonce[32], client[65], current PIN[6], argument[16], signature[64].
    memset(out, 0, 84);
    out[0] = 1;
    out[1] = p[1];
    out[2] = 1;
    if (!access_lock || !xSemaphoreTake(access_lock, 0))
        return;
    if (!ready || !policy.usb || p[0] != 1)
        goto done;
    if (!lp_usb_suffix(out + 38))
        goto done;
    if (!p[1]) {
        esp_fill_random(challenge, sizeof challenge);
        expires = esp_timer_get_time() + 15000000;
        memcpy(out + 6, challenge, 32);
        out[2] = 0;
        goto done;
    }
    if (esp_timer_get_time() >= expires || memcmp(challenge, p + 2, 32))
        goto done;
    memcpy(out + 6, challenge, 32);
    expires = 0;
    if (p[1] > 5 || (policy.client[0] ? memcmp(policy.client, p + 34, 65) != 0 : p[1] != 1) ||
        !lp_license_verify(p + 34, p, 121, p + 121))
        goto done;
    if (!verify_pin(p + 99)) {
        out[2] = 2;
        goto done;
    }
    bool ok = true;
    if (p[1] == 1 && !policy.client[0]) {
        policy_t next = policy;
        memcpy(next.client, p + 34, 65);
        ok = save(next);
    } else if (p[1] == 3) {
        uint8_t n = p[105];
        ok = n <= 15 && n >= 7 && p[108] == 0 &&
             (p[106] == 2 ? lp_settings_write_extension(p + 106, n) : lp_settings_write(p + 106, n));
    } else if (p[1] == 4)
        ok = change(p[105], p + 106);
    else if (p[1] == 5)
        ok = change(flags() | 4, p + 106);
    if (ok) {
        out[2] = 0;
        if (p[1] != 5 && policy.usb)
            lp_settings_read_extension(out + 40);
    }
done:
    out[3] = flags();
    uint16_t secs = remaining();
    out[4] = secs;
    out[5] = secs >> 8;
    xSemaphoreGive(access_lock);
}

bool lp_access_local_unlock(const uint8_t pin[6]) {
    if (!access_lock || !xSemaphoreTake(access_lock, 0))
        return false;
    bool ok = ready && verify_pin(pin);
    if (ok)
        local_until = esp_timer_get_time() + 60000000;
    xSemaphoreGive(access_lock);
    return ok;
}
void lp_access_local_lock(void) {
    if (access_lock && xSemaphoreTake(access_lock, portMAX_DELAY)) {
        local_until = 0;
        xSemaphoreGive(access_lock);
    }
}
bool lp_access_usb_enabled(void) {
    if (!access_lock || !xSemaphoreTake(access_lock, portMAX_DELAY))
        return false;
    bool ok = ready && policy.usb;
    xSemaphoreGive(access_lock);
    return ok;
}
bool lp_access_local_toggle(void) {
    if (!access_lock || !xSemaphoreTake(access_lock, 0))
        return false;
    bool ok = ready && (!policy.pin || esp_timer_get_time() < local_until) &&
              change((flags() & 2) | !policy.usb, NULL);
    xSemaphoreGive(access_lock);
    return ok;
}
