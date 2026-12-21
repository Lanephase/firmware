#pragma once
/* Signed licence records, CTG1 types 17 and 18. See protocol/ctg1/README.md. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LP_LICENSE_POINT = 65, LP_LICENSE_SCALAR = 32, LP_LICENSE_SIGNATURE = 64 };

/* Runs one request. Writes exactly CTG1_LICENSE_REPLY bytes to out and returns
 * a CTG1 credential status. The body is zeroed whenever the status is not OK. */
uint8_t lp_license(bool usb, uint32_t epoch, uint8_t op, const uint8_t *data, size_t length, uint8_t *out);
/* True when an issuer key is stored. Advertised as feature bit 9. */
bool lp_license_provisioned(void);

/* P-256 with SHA-256, raw r||s signatures and X9.63 uncompressed points.
 * license_crypto.c implements these with PSA; host tests use OpenSSL. */
bool lp_license_verify(const uint8_t point[LP_LICENSE_POINT], const uint8_t *message, size_t length,
                       const uint8_t signature[LP_LICENSE_SIGNATURE]);
bool lp_license_sign(const uint8_t scalar[LP_LICENSE_SCALAR], const uint8_t *message, size_t length,
                     uint8_t signature[LP_LICENSE_SIGNATURE]);
bool lp_license_generate(uint8_t scalar[LP_LICENSE_SCALAR]);
bool lp_license_public(const uint8_t scalar[LP_LICENSE_SCALAR], uint8_t point[LP_LICENSE_POINT]);
bool lp_license_valid_point(const uint8_t point[LP_LICENSE_POINT]);
bool lp_license_sha256(const uint8_t *data, size_t length, uint8_t hash[32]);
