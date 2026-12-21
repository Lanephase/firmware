/*
 * Signed licence record, CTG1 types 17 and 18.
 *
 * The issuer's P-256 public key is written once over USB. Until then every
 * operation except status and provisioning fails, so builds without a
 * provisioned key stay inert. The receiver owns a P-256 device key that never
 * leaves it. A licence is the issuer's ECDSA P-256/SHA-256 signature over
 *
 *     "Lanephase-License-v1" || 'L' || SHA-256(device point) || JSON
 *
 * and is therefore valid on one receiver only. The JSON is stored minified and
 * returned byte for byte. The firmware never interprets its fields.
 *
 * The signature authorises an install, so USB or any secured BLE session may
 * install. Removing needs USB or the authenticated owner. Clients decide
 * whether a licence unlocks anything: they verify the record with their own
 * copy of the issuer key and ask the receiver to prove possession of the
 * device key with a fresh challenge. Without Secure Boot, flash encryption and
 * NVS encryption, anyone with physical access can read the device key and
 * replace the issuer key.
 */
#include "license.h"
#include "ctg1.h"
#include "nvs_budget.h"
#include <stdlib.h>
#include <string.h>
#ifndef LP_LICENSE_HOST_TEST
#include "esp_efuse.h"
#include "esp_secure_boot.h"
#include "lp_ble.h"
#include "lp_nvs.h"
#include "nvs.h"
#include "sdkconfig.h"
#endif

enum {
    STATUS = CTG1_LICENSE_OP_STATUS,
    READ = CTG1_LICENSE_OP_READ,
    INSTALL = CTG1_LICENSE_OP_INSTALL,
    PROVE = CTG1_LICENSE_OP_PROVE,
    REMOVE = CTG1_LICENSE_OP_REMOVE,
    PROVISION = CTG1_LICENSE_OP_PROVISION,
};
enum {
    OK = CTG1_CREDENTIAL_STATUS_OK,
    SESSION = CTG1_CREDENTIAL_STATUS_SESSION,
    MISSING = CTG1_CREDENTIAL_STATUS_MISSING,
    EXISTS = CTG1_CREDENTIAL_STATUS_EXISTS,
    INVALID = CTG1_CREDENTIAL_STATUS_INVALID,
    STORAGE = CTG1_CREDENTIAL_STATUS_STORAGE,
    CRYPTO = CTG1_CREDENTIAL_STATUS_CRYPTO,
    UNSUPPORTED = CTG1_CREDENTIAL_STATUS_UNSUPPORTED,
};
enum { JSON_MAX = CTG1_LICENSE_JSON_MAX, RECORD_MAX = LP_LICENSE_SIGNATURE + JSON_MAX, NONCE = 32 };
/* Reply body offsets. */
enum { OUT_FLAGS = 0, OUT_LENGTH = 2, OUT_POINT = 4, OUT_SIGNATURE = OUT_POINT + LP_LICENSE_POINT,
       OUT_JSON = OUT_SIGNATURE + LP_LICENSE_SIGNATURE };
_Static_assert(OUT_JSON + JSON_MAX <= CTG1_LICENSE_REPLY, "licence reply too small");
_Static_assert((int)RECORD_MAX <= (int)LAB_VAULT_LIMIT, "licence record exceeds its NVS budget");

static const char domain[] = CTG1_LICENSE_DOMAIN;
enum { DOMAIN = sizeof(domain) - 1, TRANSCRIPT = DOMAIN + 1 + 32 + JSON_MAX };

typedef enum { ISSUER, DEVICE, RECORD } item_t;

#ifndef LP_LICENSE_HOST_TEST
static const char *const names[] = { LP_NVS_LICENSE_ISSUER, LP_NVS_LICENSE_DEVICE, LP_NVS_LICENSE_RECORD };

/* Returns OK, MISSING or STORAGE. A stored item of unexpected size is STORAGE. */
static int storage_get(item_t item, uint8_t *data, size_t capacity, size_t *size)
{
    nvs_handle_t h;
    esp_err_t error = nvs_open(LP_NVS_LICENSE_NAMESPACE, NVS_READONLY, &h);
    if (error == ESP_ERR_NVS_NOT_FOUND)
        return MISSING;
    if (error != ESP_OK)
        return STORAGE;
    *size = capacity;
    error = nvs_get_blob(h, names[item], data, size);
    nvs_close(h);
    if (error == ESP_ERR_NVS_NOT_FOUND)
        return MISSING;
    return error == ESP_OK ? OK : STORAGE;
}

/* data == NULL erases the item. */
static int storage_set(item_t item, const uint8_t *data, size_t size)
{
    nvs_handle_t h;
    if (data) {
        nvs_stats_t stats;
        if (nvs_get_stats(NULL, &stats) != ESP_OK || !lab_write_fits(stats.available_entries, size))
            return STORAGE;
    }
    if (nvs_open(LP_NVS_LICENSE_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
        return STORAGE;
    esp_err_t error = data ? nvs_set_blob(h, names[item], data, size) : nvs_erase_key(h, names[item]);
    if (error == ESP_OK)
        error = nvs_commit(h);
    nvs_close(h);
    return error == ESP_OK ? OK : STORAGE;
}

static bool secure_boot(void) { return esp_secure_boot_enabled(); }
static bool flash_encryption(void) { return esp_efuse_is_flash_encryption_enabled(); }
static bool nvs_encryption(void)
{
#if CONFIG_NVS_ENCRYPTION
    return true;
#else
    return false;
#endif
}
#else
static int storage_get(item_t item, uint8_t *data, size_t capacity, size_t *size);
static int storage_set(item_t item, const uint8_t *data, size_t size);
static bool secure_boot(void);
static bool flash_encryption(void);
static bool nvs_encryption(void);
static bool lp_ble_session_ready(uint32_t epoch);
static bool lp_ble_credential_ready(uint32_t epoch);
#endif

typedef struct {
    uint8_t issuer[LP_LICENSE_POINT];
    uint8_t scalar[LP_LICENSE_SCALAR];
    uint8_t point[LP_LICENSE_POINT];
    uint8_t record[RECORD_MAX];
    uint8_t transcript[TRANSCRIPT];
    size_t record_size;
    bool issued, device, licensed;
} context_t;

static void scrub(void *data, size_t count)
{
    volatile uint8_t *p = data;
    while (count--)
        *p++ = 0;
}

/* A licence is one JSON object without insignificant whitespace. The issuer's
 * signature vouches for the content. This check keeps the stored form canonical
 * so that the signed bytes and the returned bytes are always identical. */
static bool minified(const uint8_t *json, size_t size)
{
    if (size < 2 || size > JSON_MAX || json[0] != '{' || json[size - 1] != '}')
        return false;
    bool string = false, escape = false;
    unsigned depth = 0;
    for (size_t i = 0; i < size; ++i) {
        uint8_t b = json[i];
        if (b < 0x20 || b == 0x7f)
            return false;
        if (string) {
            if (escape)
                escape = false;
            else if (b == '\\')
                escape = true;
            else if (b == '"')
                string = false;
            continue;
        }
        if (b == ' ')
            return false;
        if (b == '"') {
            string = true;
        } else if (b == '{' || b == '[') {
            if (++depth > 8)
                return false;
        } else if (b == '}' || b == ']') {
            if (!depth--)
                return false;
            if (!depth && i != size - 1)
                return false;
        }
    }
    return !string && !depth;
}

/* domain || label || SHA-256(device point) || tail */
static size_t transcript(context_t *c, char label, const uint8_t *tail, size_t size)
{
    memcpy(c->transcript, domain, DOMAIN);
    c->transcript[DOMAIN] = (uint8_t)label;
    if (!lp_license_sha256(c->point, LP_LICENSE_POINT, c->transcript + DOMAIN + 1))
        return 0;
    memcpy(c->transcript + DOMAIN + 33, tail, size);
    return DOMAIN + 33 + size;
}

static bool genuine(context_t *c, const uint8_t *record, size_t size)
{
    if (size < LP_LICENSE_SIGNATURE + 2 || size > RECORD_MAX ||
        !minified(record + LP_LICENSE_SIGNATURE, size - LP_LICENSE_SIGNATURE))
        return false;
    size_t n = transcript(c, 'L', record + LP_LICENSE_SIGNATURE, size - LP_LICENSE_SIGNATURE);
    return n && lp_license_verify(c->issuer, c->transcript, n, record);
}

static int load(context_t *c)
{
    size_t size = 0;
    int status = storage_get(ISSUER, c->issuer, sizeof(c->issuer), &size);
    if (status == STORAGE || (status == OK && size != LP_LICENSE_POINT))
        return STORAGE;
    c->issued = status == OK;
    status = storage_get(DEVICE, c->scalar, sizeof(c->scalar), &size);
    if (status == STORAGE || (status == OK && size != LP_LICENSE_SCALAR))
        return STORAGE;
    c->device = status == OK;
    if (c->device && !lp_license_public(c->scalar, c->point))
        return CRYPTO;
    status = storage_get(RECORD, c->record, sizeof(c->record), &c->record_size);
    if (status == STORAGE)
        return STORAGE;
    if (status != OK)
        c->record_size = 0;
    /* A record counts only while it verifies under the current issuer and device key. */
    c->licensed = c->issued && c->device && c->record_size && genuine(c, c->record, c->record_size);
    return OK;
}

static void flags(const context_t *c, uint8_t *out)
{
    out[OUT_FLAGS] = (c->issued ? CTG1_LICENSE_FLAG_PROVISIONED : 0) | (c->device ? CTG1_LICENSE_FLAG_DEVICE : 0) |
                     (c->licensed ? CTG1_LICENSE_FLAG_LICENSED : 0) |
                     (secure_boot() ? CTG1_LICENSE_FLAG_SECURE_BOOT : 0) |
                     (flash_encryption() ? CTG1_LICENSE_FLAG_FLASH_ENCRYPTION : 0) |
                     (nvs_encryption() ? CTG1_LICENSE_FLAG_NVS_ENCRYPTION : 0);
}

static void put_record(const context_t *c, uint8_t *out)
{
    memcpy(out + OUT_POINT, c->point, LP_LICENSE_POINT);
    if (!c->licensed)
        return;
    size_t json = c->record_size - LP_LICENSE_SIGNATURE;
    out[OUT_LENGTH] = (uint8_t)json;
    out[OUT_LENGTH + 1] = (uint8_t)(json >> 8);
    memcpy(out + OUT_SIGNATURE, c->record, c->record_size);
}

static int command(context_t *c, bool usb, uint32_t epoch, uint8_t op, const uint8_t *data, size_t size,
                   uint8_t *out)
{
    if (!usb && !lp_ble_session_ready(epoch))
        return SESSION;
    int status = load(c);
    if (status != OK)
        return status;
    flags(c, out);
    if (op == STATUS) {
        /* Flags and JSON length only. Neither key nor record leaves on a status query. */
        if (c->licensed) {
            out[OUT_LENGTH] = (uint8_t)(c->record_size - LP_LICENSE_SIGNATURE);
            out[OUT_LENGTH + 1] = (uint8_t)((c->record_size - LP_LICENSE_SIGNATURE) >> 8);
        }
        return OK;
    }
    if (op == PROVISION) {
        /* Write-once and physical: the key is never replaced over the protocol. */
        if (!usb)
            return SESSION;
        if (c->issued)
            return EXISTS;
        if (!lp_license_valid_point(data))
            return INVALID;
        status = storage_set(ISSUER, data, LP_LICENSE_POINT);
        if (status == OK)
            out[OUT_FLAGS] |= CTG1_LICENSE_FLAG_PROVISIONED;
        return status;
    }
    if (!c->issued)
        return UNSUPPORTED;
    if (op == REMOVE) {
        if (!usb && !lp_ble_credential_ready(epoch))
            return SESSION;
        if (!c->record_size)
            return MISSING;
        status = storage_set(RECORD, NULL, 0);
        if (status == OK)
            out[OUT_FLAGS] &= (uint8_t)~CTG1_LICENSE_FLAG_LICENSED;
        return status;
    }
    if (op == READ && !c->device) {
        /* The first read creates the device key. It is never exported or replaced. */
        if (!lp_license_generate(c->scalar) || !lp_license_public(c->scalar, c->point))
            return CRYPTO;
        status = storage_set(DEVICE, c->scalar, LP_LICENSE_SCALAR);
        if (status != OK)
            return status;
        c->device = true;
        out[OUT_FLAGS] |= CTG1_LICENSE_FLAG_DEVICE;
    }
    if (!c->device)
        return MISSING;
    if (op == INSTALL) {
        if (!genuine(c, data, size))
            return INVALID;
        if (!usb && !lp_ble_session_ready(epoch))
            return SESSION;
        status = storage_set(RECORD, data, size);
        if (status != OK)
            return status;
        memcpy(c->record, data, size);
        c->record_size = size;
        c->licensed = true;
        out[OUT_FLAGS] |= CTG1_LICENSE_FLAG_LICENSED;
    }
    if (op == PROVE) {
        /* Binds the reply to the client's fresh challenge and this device key only. */
        size_t n = transcript(c, 'P', data, NONCE);
        if (!n || !lp_license_sign(c->scalar, c->transcript, n, out + OUT_SIGNATURE))
            return CRYPTO;
        memcpy(out + OUT_POINT, c->point, LP_LICENSE_POINT);
        return OK;
    }
    put_record(c, out);
    return OK;
}

uint8_t lp_license(bool usb, uint32_t epoch, uint8_t op, const uint8_t *data, size_t length, uint8_t *out)
{
    static const size_t low[] = CTG1_LICENSE_MIN_LENGTHS, high[] = CTG1_LICENSE_MAX_LENGTHS;
    _Static_assert(sizeof(low) / sizeof(low[0]) == PROVISION + 1, "one length range per operation");
    memset(out, 0, CTG1_LICENSE_REPLY);
    if (op > PROVISION || length < low[op] || length > high[op] || (length && !data))
        return INVALID;
    context_t *c = calloc(1, sizeof(*c));
    if (!c)
        return STORAGE;
    int status = command(c, usb, epoch, op, data, length, out);
    scrub(c, sizeof(*c));
    free(c);
    if (status != OK)
        memset(out, 0, CTG1_LICENSE_REPLY);
    return (uint8_t)status;
}

bool lp_license_provisioned(void)
{
    uint8_t issuer[LP_LICENSE_POINT];
    size_t size = 0;
    return storage_get(ISSUER, issuer, sizeof(issuer), &size) == OK && size == LP_LICENSE_POINT;
}
