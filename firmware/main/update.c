#include <stdbool.h>
#include <stdatomic.h>
#include "settings.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lp_ble.h"
#include "platform.h"
#include "ctg1.h"
#include "esp_ota_ops.h"
#include "esp_secure_boot.h"
#include "esp_timer.h"
#include "ui/ui.h"

/* Accessed only by the single Embassy executor. A write never targets the
 * running app. A successful selection holds the inactive slot until reboot. */
static struct {
    bool active;
    bool staged;
    bool usb;
    uint32_t epoch;
    esp_ota_handle_t handle;
    const esp_partition_t *target;
    uint32_t expected;
    uint32_t received;
    int64_t deadline;
} update;

// The BLE host and LVGL task must never reset a device during erase, write or verification.
enum { IDLE, WRITING, STAGED, RESTARTING };
static atomic_int maintenance = IDLE;
static int before_restart;

bool lp_update_reserve_restart(bool restart_only)
{
    int prior = IDLE;
    if (!atomic_compare_exchange_strong(&maintenance, &prior, RESTARTING)) {
        if (!restart_only || prior != STAGED ||
            !atomic_compare_exchange_strong(&maintenance, &prior, RESTARTING)) return false;
    }
    before_restart = prior;
    return true;
}

void lp_update_release_restart(void)
{
    atomic_store(&maintenance, before_restart);
}

static void cancel_update(void)
{
    if (update.active) (void)esp_ota_abort(update.handle);
    update.active = false;
    atomic_store(&maintenance, IDLE);
    lp_ui_update(LP_OTA_INTERRUPTED, 0, 0);
}

static bool read_identity(const char version[32], uint16_t numbers[3], const char **board)
{
    const char *end = memchr(version, '\0', 32);
    if (end == NULL) return false;
    const char *p = version;
    for (size_t i = 0; i < 3; ++i) {
        uint32_t number = 0;
        if (p == end || *p < '0' || *p > '9') return false;
        while (p != end && *p >= '0' && *p <= '9') {
            number = number * 10 + (uint32_t)(*p++ - '0');
            if (number > UINT16_MAX) return false;
        }
        if (p == end || *p++ != (i == 2 ? '@' : '.')) return false;
        numbers[i] = (uint16_t)number;
    }
    if (end - p != 12) return false;
    for (const char *digit = p; digit != end; ++digit) {
        if (!((*digit >= '0' && *digit <= '9') || (*digit >= 'a' && *digit <= 'f'))) return false;
    }
    *board = p;
    return true;
}

static bool is_update_for_board(const esp_app_desc_t *running, const esp_app_desc_t *candidate)
{
    uint16_t installed_version[3], update_version[3];
    const char *installed_board, *update_board;
    if (!read_identity(running->version, installed_version, &installed_board) ||
        !read_identity(candidate->version, update_version, &update_board) ||
        strcmp(installed_board, update_board) != 0) return false;
    for (size_t i = 0; i < 3; ++i) {
        if (installed_version[i] != update_version[i]) {
            return update_version[i] > installed_version[i];
        }
    }
    return false;
}

/* Read-only discovery. Never return the staged identity before reboot. */
uint8_t lp_platform_identity(uint8_t version[32])
{
    esp_app_desc_t running;
    memset(version, 0, 32);
    const esp_partition_t *partition = esp_ota_get_running_partition();
    if (!partition || esp_ota_get_partition_description(partition, &running) != ESP_OK) return 0;
    const char *end = memchr(running.version, 0, 32);
    if (!end) return 0;
    memcpy(version, running.version, (size_t)(end - running.version));
    uint16_t numbers[3];
    const char *board;
    if (!read_identity(running.version, numbers, &board)) return 0;
#if CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME
    return esp_secure_boot_enabled() ? 0 : 1;
#elif CONFIG_SECURE_BOOT
    return esp_secure_boot_enabled() ? 2 : 0;
#else
    return 0;
#endif
}

#if CONFIG_SECURE_BOOT || CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT
/* Production credentials require a separately qualified security module. */
uint8_t lp_lab_credentials(uint32_t epoch,uint8_t op,const uint8_t *data,size_t length,uint8_t *out)
{
    (void)epoch; (void)op; (void)data; (void)length; (void)out;
    return 8;
}
#endif

// Shared with the settings channel. Never inspect the executor-owned fields here.
bool lp_update_staged(void)
{
    return atomic_load(&maintenance) == STAGED;
}

bool lp_update_pending(void)
{
    return atomic_load(&maintenance) != IDLE;
}

void lp_update_expire(void)
{
    if (update.active &&
        (esp_timer_get_time() >= update.deadline ||
         (!update.usb && !lp_ble_session_ready(update.epoch)))) cancel_update();
}

int32_t lp_update_command(bool usb, uint32_t epoch, uint8_t operation,
                            uint32_t value, const uint8_t *data, size_t length)
{
#if CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME
    if (esp_secure_boot_enabled()) return ESP_ERR_INVALID_STATE;
#elif CONFIG_SECURE_BOOT
    if (!esp_secure_boot_enabled()) return ESP_ERR_NOT_SUPPORTED;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif

    lp_update_expire();
    if (!usb && !lp_ble_session_ready(epoch)) return ESP_ERR_INVALID_STATE;
    if (update.staged) return ESP_ERR_INVALID_STATE;

    if (operation == CTG1_UPDATE_OP_BEGIN) {
        if (update.active) return ESP_ERR_INVALID_STATE;
        const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
        if (value < 8192 || value % 4096 != 0 || target == NULL || value > target->size ||
            lp_platform_slot() != target->size) return ESP_ERR_INVALID_SIZE;
        int prior = IDLE;
        if (!atomic_compare_exchange_strong(&maintenance, &prior, WRITING)) return ESP_ERR_INVALID_STATE;
        esp_err_t err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &update.handle);
        if (err != ESP_OK) {
            atomic_store(&maintenance, IDLE);
            return err;
        }
        update.active = true;
        update.usb = usb;
        update.epoch = epoch;
        update.target = target;
        update.expected = value;
        update.received = 0;
        update.deadline = esp_timer_get_time() + 30000000LL;
        lp_ui_update(LP_OTA_RECEIVING, 0, value);
        return ESP_OK;
    }
    if (!update.active || update.usb != usb || update.epoch != epoch) return ESP_ERR_INVALID_STATE;
    if (operation == CTG1_UPDATE_OP_CANCEL) {
        cancel_update();
        return ESP_OK;
    }
    if (operation == CTG1_UPDATE_OP_WRITE) {
        if (value != update.received || length == 0 || length > CTG1_MAX_CHUNK ||
            length > update.expected - update.received) return ESP_ERR_INVALID_SIZE;
        esp_err_t err = esp_ota_write(update.handle, data, length);
        if (err != ESP_OK) {
            cancel_update();
            return err;
        }
        update.received += (uint32_t)length;
        lp_ui_update(LP_OTA_RECEIVING, update.received, update.expected);
        update.deadline = esp_timer_get_time() + 30000000LL;
        return ESP_OK;
    }
    if (operation != CTG1_UPDATE_OP_FINISH || update.received != update.expected) return ESP_ERR_INVALID_SIZE;

    /* Both RSA profiles require ESP-IDF signature verification in esp_ota_end.
     * Only a successful verification can change the next boot slot. */
    update.active = false;
    lp_ui_update(LP_OTA_VERIFYING, 0, 0);
    esp_err_t err = esp_ota_end(update.handle);
    if (err != ESP_OK) {
        atomic_store(&maintenance, IDLE);
        lp_ui_update(LP_OTA_REJECTED, 0, 0);
        return err;
    }

    esp_app_desc_t running, candidate;
    err = esp_ota_get_partition_description(esp_ota_get_running_partition(), &running);
    if (err == ESP_OK) err = esp_ota_get_partition_description(update.target, &candidate);
    if (err == ESP_OK &&
        (strncmp(candidate.project_name, running.project_name, sizeof(running.project_name)) != 0 ||
         candidate.secure_version < running.secure_version ||
         !is_update_for_board(&running, &candidate))) err = ESP_ERR_OTA_VALIDATE_FAILED;
    if (err != ESP_OK) {
        atomic_store(&maintenance, IDLE);
        lp_ui_update(LP_OTA_REJECTED, 0, 0);
        return err;
    }
    if (!usb && !lp_ble_session_ready(epoch)) {
        atomic_store(&maintenance, IDLE);
        lp_ui_update(LP_OTA_INTERRUPTED, 0, 0);
        return ESP_ERR_INVALID_STATE;
    }
    err = esp_ota_set_boot_partition(update.target);
    update.staged = err == ESP_OK;
#if CONFIG_LP_UI
    if (update.staged) lp_ui_track_ota(update.target->subtype);
#endif
    atomic_store(&maintenance, update.staged ? STAGED : IDLE);
    lp_ui_update(update.staged ? LP_OTA_STAGED : LP_OTA_REJECTED, 0, 0);
    return err;
}
