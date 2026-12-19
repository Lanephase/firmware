#include <assert.h>
#include <string.h>
#include "esp_ota_ops.h"

extern int32_t lp_update_command(bool, uint32_t, uint8_t, uint32_t,
                                   const uint8_t *, size_t);
extern void lp_update_expire(void);
extern bool lp_update_pending(void);
extern bool lp_update_staged(void);
extern bool lp_update_reserve_restart(bool);
extern void lp_update_release_restart(void);
extern uint8_t lp_platform_identity(uint8_t version[32]);
static bool secure;
static uint32_t epoch = 5;
static int aborts, selects, signature_status;
static int64_t now;
static const esp_partition_t running = { 0x1e0000 }, inactive = { 0x1e0000 };
static esp_app_desc_t installed = { "lanephase-firmware", "0.5.0@a123456789ab", 2 };
static esp_app_desc_t candidate = { "lanephase-firmware", "0.6.0@a123456789ab", 2 };
static const uint8_t data[1024] = { 0xe9, 1, 2 };

bool esp_secure_boot_enabled(void) { return secure; }
uint32_t lp_platform_slot(void) { return inactive.size; }
bool lp_ble_session_ready(uint32_t supplied) { return supplied == epoch; }
int64_t esp_timer_get_time(void) { return now; }
const esp_partition_t *esp_ota_get_running_partition(void) { return &running; }
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *p) {
    assert(p == NULL); return &inactive;
}
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t n, esp_ota_handle_t *out) {
    assert(p == &inactive && n == OTA_WITH_SEQUENTIAL_WRITES);
    *out = 1; return ESP_OK;
}
esp_err_t esp_ota_abort(esp_ota_handle_t h) { assert(h == 1); ++aborts; return ESP_OK; }
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *b, size_t n) {
    assert(h == 1 && b == data && n == sizeof(data)); return ESP_OK;
}
esp_err_t esp_ota_end(esp_ota_handle_t h) {
    assert(h == 1); return signature_status;
}
esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *out) {
    assert(p == &running || p == &inactive);
    *out = p == &running ? installed : candidate;
    return ESP_OK;
}
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p) {
    assert(p == &inactive && signature_status == ESP_OK); ++selects; return ESP_OK;
}

static int command(bool usb, uint32_t session, uint8_t operation, uint32_t value) {
    return lp_update_command(usb, session, operation, value,
        operation == 2 ? data : NULL, operation == 2 ? sizeof(data) : 0);
}

static void stage(void) {
    assert(command(false, epoch, 1, 8192) == ESP_OK);
    assert(lp_update_pending());
    assert(!lp_update_reserve_restart(false) && !lp_update_reserve_restart(true));
    assert(command(false, epoch, 2, 1) == ESP_ERR_INVALID_SIZE);
    assert(command(false, epoch, 3, 0) == ESP_ERR_INVALID_SIZE);
    for (unsigned offset=0; offset<8192; offset+=sizeof(data))
        assert(command(false, epoch, 2, offset) == ESP_OK);
}

int main(void) {
    uint8_t version[32];
    assert(!lp_update_pending());
#if CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT
    const int expected_profile = 1;
    secure = true;
    assert(lp_platform_identity(version) == 0);
    assert(command(false, epoch, 1, 8192) == ESP_ERR_INVALID_STATE);
    secure = false;
#else
    const int expected_profile = 2;
    assert(lp_platform_identity(version) == 0);
    assert(command(false, epoch, 1, 8192) == ESP_ERR_NOT_SUPPORTED);
    secure = true;
#if !CONFIG_SECURE_BOOT
    assert(lp_platform_identity(version) == 0);
    assert(command(false, epoch, 1, 8192) == ESP_ERR_NOT_SUPPORTED);
    return 0;
#endif
#endif
    assert(lp_update_reserve_restart(false));
    assert(command(false, epoch, 1, 8192) == ESP_ERR_INVALID_STATE);
    lp_update_release_restart();
    assert(lp_platform_identity(version) == expected_profile);
    assert(memcmp(version, installed.version, 32) == 0);
    assert(command(false, epoch, 1, 4096) == ESP_ERR_INVALID_SIZE);
    assert(command(false, epoch, 1, 8193) == ESP_ERR_INVALID_SIZE);
    assert(command(false, epoch - 1, 1, sizeof(data)) == ESP_ERR_INVALID_STATE);
    stage();
    assert(command(true, 0, 4, 0) == ESP_ERR_INVALID_STATE && aborts == 0);
    ++epoch;
    lp_update_expire();
    assert(aborts == 1 && command(false, epoch, 3, 0) == ESP_ERR_INVALID_STATE);
    stage();
    now += 30000000LL;
    lp_update_expire();
    assert(aborts == 2 && !lp_update_pending());

    stage();
    signature_status = ESP_ERR_OTA_VALIDATE_FAILED;
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    signature_status = ESP_OK;
    strcpy(candidate.project_name, "unrelated-firmware");
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    strcpy(candidate.project_name, installed.project_name);
    strcpy(candidate.version, "0.6.0@b123456789ab");
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    strcpy(candidate.version, "0.4.99@a123456789ab");
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    strcpy(candidate.version, "0.10.0@a123456789ab");
    candidate.secure_version = 1;
    stage();
    assert(command(false, epoch, 3, 0) == ESP_ERR_OTA_VALIDATE_FAILED && selects == 0);
    candidate.secure_version = 2;
    stage();
    assert(command(false, epoch, 3, 0) == ESP_OK && selects == 1);
    assert(lp_update_staged() && !lp_update_reserve_restart(false));
    assert(lp_update_reserve_restart(true));
    lp_update_release_restart();
    assert(lp_update_staged());
    assert(command(false, epoch, 1, 8192) == ESP_ERR_INVALID_STATE);
    assert(lp_update_pending());
    assert(lp_platform_identity(version) == expected_profile);
    assert(memcmp(version, installed.version, 32) == 0);
    memset(installed.version, 'X', 32);
    assert(lp_platform_identity(version) == 0 && version[0] == 0);
    return 0;
}
