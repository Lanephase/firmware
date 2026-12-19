/*
 * Developer-only, private Lanephase test domain. No ETSI authorization,
 * no traffic signing, no arbitrary signing API, no OTA or eFuse key access.
 * The encrypted NVS record is unlocked only for one command at a time.
 */
#include "psa/crypto.h"
#include "ctg1.h"
#include "nvs_budget.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifndef LAB_HOST_TEST
#include "lp_ble.h"
#include "esp_efuse.h"
#include "esp_secure_boot.h"
#include "lp_nvs.h"
#include "nvs.h"
#include "sdkconfig.h"
#endif

enum {
    INFO = CTG1_CREDENTIAL_OP_STATUS,
    CREATE = CTG1_CREDENTIAL_OP_CREATE,
    PUBLIC_KEYS = CTG1_CREDENTIAL_OP_READ,
    INSTALL = CTG1_CREDENTIAL_OP_INSTALL,
    PROVE = CTG1_CREDENTIAL_OP_PROVE,
    CERTIFICATES = CTG1_CREDENTIAL_OP_CERTIFICATES,
    REMOVE = CTG1_CREDENTIAL_OP_REMOVE,
    ROTATE = CTG1_CREDENTIAL_OP_ROTATE,
};
enum {
    OK_LAB = CTG1_CREDENTIAL_STATUS_OK,
    SESSION = CTG1_CREDENTIAL_STATUS_SESSION,
    MISSING = CTG1_CREDENTIAL_STATUS_MISSING,
    EXISTS = CTG1_CREDENTIAL_STATUS_EXISTS,
    INVALID = CTG1_CREDENTIAL_STATUS_INVALID,
    STORAGE = CTG1_CREDENTIAL_STATUS_STORAGE,
    CRYPTO = CTG1_CREDENTIAL_STATUS_CRYPTO,
    EXPIRED = CTG1_CREDENTIAL_STATUS_EXPIRED,
    UNSUPPORTED = CTG1_CREDENTIAL_STATUS_UNSUPPORTED,
};
enum { PRESENT = 1, AUTH = 2, BOOT = 4, FLASH = 8, ISSUED = 16 };
enum { REPLY = 196, DATE_BYTES = 24, RECORD = 152 };
static const uint8_t domain[] = "Lanephase-Lab-v1";
typedef struct {
    uint8_t keys[2][32];
    uint8_t authority[65];
    uint8_t certs[RECORD];
} vault_t;
typedef struct {
    uint8_t nonce[12], ciphertext[sizeof(vault_t) + 16];
} envelope_t;
_Static_assert(sizeof(envelope_t) <= LAB_VAULT_LIMIT, "Lab vault exceeds its NVS budget");
static void scrub(void *data, size_t count) {
    volatile uint8_t *p = data;
    while (count--)
        *p++ = 0;
}
static uint64_t seconds_le(const uint8_t *p) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value |= (uint64_t)p[i] << (8 * i);
    return value;
}

#ifndef LAB_HOST_TEST
static int storage_read(envelope_t *record) {
    nvs_handle_t h;
    esp_err_t error = nvs_open(LP_NVS_LAB_NAMESPACE, NVS_READONLY, &h);
    if (error == ESP_ERR_NVS_NOT_FOUND)
        return MISSING;
    if (error != ESP_OK)
        return STORAGE;
    size_t size = sizeof(*record);
    error = nvs_get_blob(h, LP_NVS_LAB_VAULT, record, &size);
    nvs_close(h);
    if (error == ESP_ERR_NVS_NOT_FOUND)
        return MISSING;
    return error == ESP_OK && size == sizeof(*record) ? OK_LAB : STORAGE;
}
static int storage_save(const envelope_t *record) {
    nvs_handle_t h;
    if (record) {
        nvs_stats_t stats;
        if (nvs_get_stats(NULL, &stats) != ESP_OK ||
            !lab_write_fits(stats.available_entries, sizeof(*record)))
            return STORAGE;
    }
    if (nvs_open(LP_NVS_LAB_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
        return STORAGE;
    esp_err_t error =
        record ? nvs_set_blob(h, LP_NVS_LAB_VAULT, record, sizeof(*record)) : nvs_erase_key(h, LP_NVS_LAB_VAULT);
    if (error == ESP_OK)
        error = nvs_commit(h);
    nvs_close(h);
    return error == ESP_OK ? OK_LAB : STORAGE;
}
#else
static int storage_read(envelope_t *record);
static int storage_save(const envelope_t *record);
#endif

static bool crypt_record(bool seal, const uint8_t *secret, vault_t *vault, envelope_t *record) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, seal ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&a, PSA_ALG_GCM);
    psa_key_id_t key = 0;
    size_t n = 0;
    if (psa_import_key(&a, secret, 32, &key) != PSA_SUCCESS)
        return false;
    psa_status_t status;
    if (seal) {
        status = psa_generate_random(record->nonce, 12);
        if (status == PSA_SUCCESS)
            status = psa_aead_encrypt(key, PSA_ALG_GCM, record->nonce, 12, domain, sizeof(domain) - 1,
                                      (uint8_t *)vault, sizeof(*vault), record->ciphertext,
                                      sizeof(record->ciphertext), &n);
    } else {
        status = psa_aead_decrypt(key, PSA_ALG_GCM, record->nonce, 12, domain, sizeof(domain) - 1,
                                  record->ciphertext, sizeof(record->ciphertext), (uint8_t *)vault,
                                  sizeof(*vault), &n);
    }
    psa_destroy_key(key);
    return status == PSA_SUCCESS && n == (seal ? sizeof(record->ciphertext) : sizeof(*vault));
}

#define SIGALG PSA_ALG_ECDSA(PSA_ALG_SHA_256)
static psa_key_attributes_t attributes(bool pub, bool generate) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, pub ? PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1)
                             : PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, pub        ? PSA_KEY_USAGE_VERIFY_HASH
                                : generate ? PSA_KEY_USAGE_EXPORT
                                           : PSA_KEY_USAGE_SIGN_HASH);
    psa_set_key_algorithm(&a, SIGALG);
    return a;
}
static bool make_key(uint8_t raw[32]) {
    psa_key_attributes_t a = attributes(false, true);
    psa_key_id_t key = 0;
    size_t size = 0;
    if (psa_generate_key(&a, &key) != PSA_SUCCESS)
        return false;
    psa_status_t status = psa_export_key(key, raw, 32, &size);
    psa_destroy_key(key);
    return status == PSA_SUCCESS && size == 32;
}

typedef struct {
    vault_t vault;
    envelope_t record;
    uint8_t public_keys[130];
    uint8_t transcript[256];
    psa_key_id_t keys[2], ca;
} context_t;

static bool load_keys(context_t *c) {
    psa_key_attributes_t a = attributes(true, false);
    if (psa_import_key(&a, c->vault.authority, 65, &c->ca) != PSA_SUCCESS)
        return false;
    a = attributes(false, false);
    for (int i = 0; i < 2; ++i) {
        size_t n = 0;
        if (psa_import_key(&a, c->vault.keys[i], 32, &c->keys[i]) != PSA_SUCCESS ||
            psa_export_public_key(c->keys[i], c->public_keys + 65 * i, 65, &n) != PSA_SUCCESS || n != 65)
            return false;
    }
    return true;
}

/* E = device enrolment, T = ticket, D/P = possession proofs.
 * The signed bytes are domain-separated from every radio and firmware format. */
static bool digest(context_t *c, uint8_t label, const uint8_t *extra, uint8_t hash[32]) {
    size_t n = sizeof(domain) - 1, out = 0;
    memcpy(c->transcript, domain, n);
    c->transcript[n++] = label;
    size_t count = label == 'E' ? 65 : 130;
    memcpy(c->transcript + n, c->public_keys, count);
    n += count;
    memcpy(c->transcript + n, c->vault.certs, DATE_BYTES);
    n += DATE_BYTES;
    if (extra) {
        memcpy(c->transcript + n, extra, 40);
        n += 40;
    }
    return psa_hash_compute(PSA_ALG_SHA_256, c->transcript, n, hash, 32, &out) == PSA_SUCCESS && out == 32;
}
static bool verify(context_t *c) {
    uint8_t hash[32];
    for (int i = 0; i < 2; ++i) {
        if (!digest(c, i ? 'T' : 'E', NULL, hash) ||
            psa_verify_hash(c->ca, SIGALG, hash, 32, c->vault.certs + DATE_BYTES + 64 * i, 64) != PSA_SUCCESS)
            return false;
    }
    return true;
}
static bool valid_times(const uint8_t *dates, uint64_t now) {
    uint64_t issued = seconds_le(dates), end = seconds_le(dates + 8), expiry = seconds_le(dates + 16);
    return issued >= 1704067200 && issued <= now && now < expiry && expiry <= end &&
           end - issued <= 30 * 86400 && expiry - issued <= 86400;
}

static int command(context_t *c, uint32_t epoch, uint8_t op, const uint8_t *data, uint8_t *out) {
    if (!lp_ble_session_ready(epoch))
        return SESSION;
    bool auth = lp_ble_credential_ready(epoch);
    int status = storage_read(&c->record);
    if (status != OK_LAB && status != MISSING)
        return status;
    out[0] = (status == OK_LAB ? PRESENT : 0) | (auth ? AUTH : 0) | (esp_secure_boot_enabled() ? BOOT : 0) |
             (esp_efuse_is_flash_encryption_enabled() ? FLASH : 0);
    if (op == INFO)
        return OK_LAB;
    if (!auth)
        return SESSION;
    if (esp_secure_boot_enabled())
        return UNSUPPORTED;
    if (psa_crypto_init() != PSA_SUCCESS)
        return CRYPTO;
    if (op == CREATE) {
        if (status == OK_LAB)
            return EXISTS;
        memcpy(c->vault.authority, data + 32, 65);
        if (!make_key(c->vault.keys[0]) || !make_key(c->vault.keys[1]))
            return CRYPTO;
    } else {
        if (status != OK_LAB)
            return MISSING;
        if (!crypt_record(false, data, &c->vault, &c->record))
            return INVALID;
    }
    if (op == REMOVE) {
        if (!lp_ble_credential_ready(epoch))
            return SESSION;
        out[0] &= ~PRESENT;
        return storage_save(NULL);
    }
    if (op == ROTATE) {
        if (!make_key(c->vault.keys[1]))
            return CRYPTO;
        memset(c->vault.certs, 0, RECORD);
    }
    if (!load_keys(c))
        return CRYPTO;
    if (op == INSTALL) {
        memcpy(c->vault.certs, data + 32, RECORD);
        if (!valid_times(c->vault.certs, seconds_le(data + 32 + RECORD)))
            return EXPIRED;
        if (!verify(c))
            return INVALID;
    }
    if (op == CREATE || op == ROTATE || op == INSTALL) {
        if (!crypt_record(true, data, &c->vault, &c->record))
            return CRYPTO;
        if (!lp_ble_credential_ready(epoch))
            return SESSION;
        status = storage_save(&c->record);
        if (status != OK_LAB)
            return status;
    }
    out[0] |= PRESENT;
    if (seconds_le(c->vault.certs))
        out[0] |= ISSUED;
    if (op == CERTIFICATES) {
        memcpy(out + 1, c->vault.certs, RECORD);
    } else if (op == PROVE) {
        /* No trusted UTC clock on the C5. This lab check uses owner time only. */
        if (!valid_times(c->vault.certs, seconds_le(data + 32)))
            return EXPIRED;
        if (!verify(c))
            return INVALID;
        for (int i = 0; i < 2; ++i) {
            uint8_t hash[32];
            size_t n = 0;
            if (!digest(c, i ? 'P' : 'D', data + 32, hash) ||
                psa_sign_hash(c->keys[i], SIGALG, hash, 32, out + 1 + 64 * i, 64, &n) != PSA_SUCCESS ||
                n != 64)
                return CRYPTO;
        }
    } else {
        memcpy(out + 1, c->public_keys, 130);
        memcpy(out + 131, c->vault.authority, 65);
    }
    return OK_LAB;
}

uint8_t lp_lab_credentials(uint32_t epoch, uint8_t op, const uint8_t *data, size_t length, uint8_t *out) {
    static const size_t lengths[] = CTG1_CREDENTIAL_LENGTHS;
    _Static_assert(sizeof(lengths) / sizeof(lengths[0]) == ROTATE + 1, "one length per operation");
    memset(out, 0, REPLY);
    if (op >= sizeof(lengths) / sizeof(lengths[0]) || length != lengths[op] || (length && !data))
        return INVALID;
    context_t *c = calloc(1, sizeof(*c));
    if (!c)
        return STORAGE;
    int status = command(c, epoch, op, data, out);
    scrub(c, sizeof(*c));
    free(c);
    if (status != OK_LAB)
        memset(out, 0, REPLY);
    return (uint8_t)status;
}
