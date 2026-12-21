/* PSA backend for the licence record: ECDSA P-256 with SHA-256. */
#include "license.h"
#include "psa/crypto.h"
#include <string.h>

#define SIGALG PSA_ALG_ECDSA(PSA_ALG_SHA_256)

static psa_key_attributes_t attributes(bool point, psa_key_usage_t usage)
{
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, point ? PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1)
                               : PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, usage);
    psa_set_key_algorithm(&a, SIGALG);
    return a;
}

bool lp_license_sha256(const uint8_t *data, size_t length, uint8_t hash[32])
{
    size_t n = 0;
    return psa_crypto_init() == PSA_SUCCESS &&
           psa_hash_compute(PSA_ALG_SHA_256, data, length, hash, 32, &n) == PSA_SUCCESS && n == 32;
}

static bool import(bool point, psa_key_usage_t usage, const uint8_t *raw, psa_key_id_t *key)
{
    psa_key_attributes_t a = attributes(point, usage);
    return psa_crypto_init() == PSA_SUCCESS &&
           psa_import_key(&a, raw, point ? LP_LICENSE_POINT : LP_LICENSE_SCALAR, key) == PSA_SUCCESS;
}

bool lp_license_valid_point(const uint8_t point[LP_LICENSE_POINT])
{
    /* Import rejects compressed encodings, the identity and points off the curve. */
    psa_key_id_t key = 0;
    bool ok = point[0] == 0x04 && import(true, PSA_KEY_USAGE_VERIFY_HASH, point, &key);
    psa_destroy_key(key);
    return ok;
}

bool lp_license_verify(const uint8_t point[LP_LICENSE_POINT], const uint8_t *message, size_t length,
                       const uint8_t signature[LP_LICENSE_SIGNATURE])
{
    uint8_t hash[32];
    psa_key_id_t key = 0;
    bool ok = point[0] == 0x04 && lp_license_sha256(message, length, hash) &&
              import(true, PSA_KEY_USAGE_VERIFY_HASH, point, &key) &&
              psa_verify_hash(key, SIGALG, hash, sizeof(hash), signature, LP_LICENSE_SIGNATURE) == PSA_SUCCESS;
    psa_destroy_key(key);
    return ok;
}

bool lp_license_sign(const uint8_t scalar[LP_LICENSE_SCALAR], const uint8_t *message, size_t length,
                     uint8_t signature[LP_LICENSE_SIGNATURE])
{
    uint8_t hash[32];
    size_t n = 0;
    psa_key_id_t key = 0;
    bool ok = lp_license_sha256(message, length, hash) && import(false, PSA_KEY_USAGE_SIGN_HASH, scalar, &key) &&
              psa_sign_hash(key, SIGALG, hash, sizeof(hash), signature, LP_LICENSE_SIGNATURE, &n) == PSA_SUCCESS &&
              n == LP_LICENSE_SIGNATURE;
    psa_destroy_key(key);
    return ok;
}

bool lp_license_generate(uint8_t scalar[LP_LICENSE_SCALAR])
{
    psa_key_attributes_t a = attributes(false, PSA_KEY_USAGE_EXPORT);
    psa_key_id_t key = 0;
    size_t n = 0;
    bool ok = psa_crypto_init() == PSA_SUCCESS && psa_generate_key(&a, &key) == PSA_SUCCESS &&
              psa_export_key(key, scalar, LP_LICENSE_SCALAR, &n) == PSA_SUCCESS && n == LP_LICENSE_SCALAR;
    psa_destroy_key(key);
    return ok;
}

bool lp_license_public(const uint8_t scalar[LP_LICENSE_SCALAR], uint8_t point[LP_LICENSE_POINT])
{
    psa_key_id_t key = 0;
    size_t n = 0;
    bool ok = import(false, PSA_KEY_USAGE_SIGN_HASH, scalar, &key) &&
              psa_export_public_key(key, point, LP_LICENSE_POINT, &n) == PSA_SUCCESS && n == LP_LICENSE_POINT;
    psa_destroy_key(key);
    return ok;
}
