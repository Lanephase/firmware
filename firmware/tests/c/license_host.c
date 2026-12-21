/* Host driver for main/license.c with an OpenSSL backend and memory storage.
 * stdin lines: "<usb 0|1> <epoch> <op> <hex payload or ->", or "corrupt", "fail".
 * stdout lines: "<status> <hex body>". Epoch 1 is the owner, 2 a bonded
 * session without owner authentication, anything else no session. */
#define LP_LICENSE_HOST_TEST
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>
#include <stdio.h>
#include "../../main/license.c"

static uint8_t items[3][RECORD_MAX];
static size_t sizes[3];
static bool present[3], failing;

static int storage_get(item_t item, uint8_t *data, size_t capacity, size_t *size)
{
    if (failing)
        return STORAGE;
    if (!present[item])
        return MISSING;
    if (sizes[item] > capacity)
        return STORAGE;
    memcpy(data, items[item], sizes[item]);
    *size = sizes[item];
    return OK;
}
static int storage_set(item_t item, const uint8_t *data, size_t size)
{
    if (failing)
        return STORAGE;
    present[item] = data != NULL;
    sizes[item] = data ? size : 0;
    if (data)
        memcpy(items[item], data, size);
    return OK;
}
static bool secure_boot(void) { return false; }
static bool flash_encryption(void) { return false; }
static bool nvs_encryption(void) { return true; }
static bool lp_ble_session_ready(uint32_t epoch) { return epoch == 1 || epoch == 2; }
static bool lp_ble_credential_ready(uint32_t epoch) { return epoch == 1; }

static EC_KEY *curve_key(void) { return EC_KEY_new_by_curve_name(NID_X9_62_prime256v1); }

bool lp_license_sha256(const uint8_t *data, size_t length, uint8_t hash[32])
{
    unsigned n = 0;
    return EVP_Digest(data, length, hash, &n, EVP_sha256(), NULL) == 1 && n == 32;
}

static EC_KEY *public_key(const uint8_t point[65])
{
    EC_KEY *key = curve_key();
    EC_POINT *p = EC_POINT_new(EC_KEY_get0_group(key));
    bool ok = point[0] == 4 && EC_POINT_oct2point(EC_KEY_get0_group(key), p, point, 65, NULL) == 1 &&
              EC_KEY_set_public_key(key, p) == 1 && EC_KEY_check_key(key) == 1;
    EC_POINT_free(p);
    if (!ok) {
        EC_KEY_free(key);
        return NULL;
    }
    return key;
}

static EC_KEY *private_key(const uint8_t scalar[32])
{
    EC_KEY *key = curve_key();
    BIGNUM *d = BN_bin2bn(scalar, 32, NULL);
    EC_POINT *p = EC_POINT_new(EC_KEY_get0_group(key));
    bool ok = EC_KEY_set_private_key(key, d) == 1 && EC_POINT_mul(EC_KEY_get0_group(key), p, d, NULL, NULL, NULL) == 1 &&
              EC_KEY_set_public_key(key, p) == 1 && EC_KEY_check_key(key) == 1;
    EC_POINT_free(p);
    BN_clear_free(d);
    if (!ok) {
        EC_KEY_free(key);
        return NULL;
    }
    return key;
}

bool lp_license_valid_point(const uint8_t point[65])
{
    EC_KEY *key = public_key(point);
    EC_KEY_free(key);
    return key != NULL;
}

bool lp_license_verify(const uint8_t point[65], const uint8_t *message, size_t length, const uint8_t signature[64])
{
    uint8_t hash[32];
    EC_KEY *key = public_key(point);
    ECDSA_SIG *sig = ECDSA_SIG_new();
    BIGNUM *r = BN_bin2bn(signature, 32, NULL), *s = BN_bin2bn(signature + 32, 32, NULL);
    bool ok = key && sig && r && s && ECDSA_SIG_set0(sig, r, s) == 1;
    if (!ok) {
        BN_free(r);
        BN_free(s);
    }
    ok = ok && lp_license_sha256(message, length, hash) && ECDSA_do_verify(hash, 32, sig, key) == 1;
    ECDSA_SIG_free(sig);
    EC_KEY_free(key);
    return ok;
}

bool lp_license_sign(const uint8_t scalar[32], const uint8_t *message, size_t length, uint8_t signature[64])
{
    uint8_t hash[32];
    EC_KEY *key = private_key(scalar);
    ECDSA_SIG *sig = key && lp_license_sha256(message, length, hash) ? ECDSA_do_sign(hash, 32, key) : NULL;
    const BIGNUM *r = NULL, *s = NULL;
    if (sig)
        ECDSA_SIG_get0(sig, &r, &s);
    bool ok = sig && BN_bn2binpad(r, signature, 32) == 32 && BN_bn2binpad(s, signature + 32, 32) == 32;
    ECDSA_SIG_free(sig);
    EC_KEY_free(key);
    return ok;
}

bool lp_license_generate(uint8_t scalar[32])
{
    EC_KEY *key = curve_key();
    bool ok = EC_KEY_generate_key(key) == 1 && BN_bn2binpad(EC_KEY_get0_private_key(key), scalar, 32) == 32;
    EC_KEY_free(key);
    return ok;
}

bool lp_license_public(const uint8_t scalar[32], uint8_t point[65])
{
    EC_KEY *key = private_key(scalar);
    bool ok = key && EC_POINT_point2oct(EC_KEY_get0_group(key), EC_KEY_get0_public_key(key),
                                        POINT_CONVERSION_UNCOMPRESSED, point, 65, NULL) == 65;
    EC_KEY_free(key);
    return ok;
}

int main(void)
{
    char line[2048];
    static uint8_t payload[1024], out[CTG1_LICENSE_REPLY];
    while (fgets(line, sizeof(line), stdin)) {
        if (!strncmp(line, "corrupt", 7)) {
            items[RECORD][sizes[RECORD] - 2] ^= 1;
            continue;
        }
        if (!strncmp(line, "fail", 4)) {
            failing = !failing;
            continue;
        }
        int usb = 0;
        unsigned epoch = 0, op = 0;
        char hex[1500] = "";
        if (sscanf(line, "%d %u %u %1499s", &usb, &epoch, &op, hex) != 4)
            return 2;
        size_t n = 0;
        if (strcmp(hex, "-"))
            for (; hex[2 * n] && hex[2 * n + 1] && n < sizeof(payload); ++n)
                sscanf(hex + 2 * n, "%2hhx", &payload[n]);
        uint8_t status = lp_license(usb, epoch, (uint8_t)op, n ? payload : NULL, n, out);
        printf("%u ", status);
        for (size_t i = 0; i < sizeof(out); ++i)
            printf("%02x", out[i]);
        printf("\n");
        fflush(stdout);
    }
    return 0;
}
