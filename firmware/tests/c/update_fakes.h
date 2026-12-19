#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
typedef int esp_ota_handle_t;
typedef struct { uint32_t size; } esp_partition_t;
typedef struct {
    char project_name[32];
    char version[32];
    uint32_t secure_version;
} esp_app_desc_t;
enum { ESP_OK, ESP_ERR_NOT_SUPPORTED, ESP_ERR_INVALID_STATE,
       ESP_ERR_INVALID_SIZE, ESP_ERR_OTA_VALIDATE_FAILED };
#define OTA_WITH_SEQUENTIAL_WRITES 0xfffffffeu
const esp_partition_t *esp_ota_get_running_partition(void);
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *);
esp_err_t esp_ota_begin(const esp_partition_t *, size_t, esp_ota_handle_t *);
esp_err_t esp_ota_abort(esp_ota_handle_t);
esp_err_t esp_ota_write(esp_ota_handle_t, const void *, size_t);
esp_err_t esp_ota_end(esp_ota_handle_t);
esp_err_t esp_ota_get_partition_description(const esp_partition_t *, esp_app_desc_t *);
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *);
