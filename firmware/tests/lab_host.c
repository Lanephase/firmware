// Memory-only adapter for the Swift/PSA interoperability tests. No radio or persistent keys.
#define LAB_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
static bool cits_ble_session_ready(uint32_t epoch) { return epoch == 1 || epoch == 2; }
static bool cits_ble_credential_ready(uint32_t epoch) { return epoch == 1; }
static bool esp_secure_boot_enabled(void) { return false; }
static bool esp_efuse_is_flash_encryption_enabled(void) { return false; }
#include "../main/lab_credentials.c"
static envelope_t storage;
static bool present;
static int storage_read(envelope_t *record) {
    if (!present)
        return MISSING;
    *record = storage;
    return OK_LAB;
}
static int storage_save(const envelope_t *record) {
    present = record != NULL;
    if (record)
        storage = *record;
    else
        memset(&storage, 0, sizeof storage);
    return OK_LAB;
}
void lab_corrupt(void) { storage.ciphertext[0] ^= 1; }
