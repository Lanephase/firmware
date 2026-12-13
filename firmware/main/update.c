#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_ota_ops.h"
#include "esp_secure_boot.h"
#include "esp_timer.h"

/* Accessed only by the USB input task. A write never targets the running slot. */
static struct {
    bool active;
    esp_ota_handle_t handle;
    const esp_partition_t *target;
    uint32_t expected;
    uint32_t received;
    int64_t deadline;
} update;

static void cancel_update(void)
{
    if (update.active) (void)esp_ota_abort(update.handle);
    update.active = false;
}

int32_t cits_update_command(uint8_t operation, uint32_t value, const uint8_t *data,
                            size_t length)
{
    if (!esp_secure_boot_enabled()) return ESP_ERR_NOT_SUPPORTED;

    int64_t now = esp_timer_get_time();
    if (update.active && now > update.deadline) cancel_update();
    if (operation == 1) {
        if (update.active) return ESP_ERR_INVALID_STATE;
        const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
        if (value == 0 || target == NULL || value > target->size) return ESP_ERR_INVALID_SIZE;
        esp_err_t err = esp_ota_begin(target, value, &update.handle);
        if (err != ESP_OK) return err;
        update.active = true;
        update.target = target;
        update.expected = value;
        update.received = 0;
        update.deadline = esp_timer_get_time() + 30000000LL;
        return ESP_OK;
    }
    if (operation == 4) {
        cancel_update();
        return ESP_OK;
    }
    if (!update.active) return ESP_ERR_INVALID_STATE;
    if (operation == 2) {
        if (value != update.received || length == 0 || length > 1024 ||
            length > update.expected - update.received) return ESP_ERR_INVALID_SIZE;
        esp_err_t err = esp_ota_write(update.handle, data, length);
        if (err != ESP_OK) {
            cancel_update();
            return err;
        }
        update.received += (uint32_t)length;
        update.deadline = esp_timer_get_time() + 30000000LL;
        return ESP_OK;
    }
    if (operation != 3 || update.received != update.expected) return ESP_ERR_INVALID_SIZE;

    /* With Secure Boot enabled esp_ota_end validates the app signature.
     * Only a successful verification can change the next boot slot. */
    update.active = false;
    esp_err_t err = esp_ota_end(update.handle);
    if (err != ESP_OK) return err;
    return esp_ota_set_boot_partition(update.target);
}
