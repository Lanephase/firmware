#include "lp_media.h"

#include <stddef.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if CONFIG_LP_BOARD_WAVESHARE_TOUCH_169
#define LP_MEDIA_HAS_RTC 1
#include "driver/i2c_master.h"
#else
#define LP_MEDIA_HAS_RTC 0
#endif

#if CONFIG_LP_BOARD_WAVESHARE_LCD_147
#define LP_MEDIA_HAS_SD 1
#else
#define LP_MEDIA_HAS_SD 0
#endif

#if LP_MEDIA_HAS_RTC || LP_MEDIA_HAS_SD
static const char *TAG = "lp-media";
static SemaphoreHandle_t s_media_lock;
#endif

#if LP_MEDIA_HAS_RTC
enum {
    RTC_ADDRESS = 0x51,
    RTC_REGISTER_CONTROL_1 = 0x00,
    RTC_REGISTER_SECONDS = 0x04,
    RTC_CONTROL_EXT_TEST = 1 << 7,
    RTC_CONTROL_STOP = 1 << 5,
    RTC_CONTROL_12_24 = 1 << 1,
    RTC_SECONDS_OS = 1 << 7,
    RTC_RETRY_COUNT = 3,
    RTC_TIMEOUT_MS = 100,
};

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_rtc_device;

static void retry_pause(void)
{
    vTaskDelay(pdMS_TO_TICKS(10));
}

static bool rtc_read_registers(uint8_t first_register, uint8_t *data, size_t length)
{
    if (!s_rtc_device || !data || length == 0) return false;

    esp_err_t error = ESP_FAIL;
    for (unsigned attempt = 0; attempt < RTC_RETRY_COUNT; ++attempt) {
        error = i2c_master_transmit_receive(s_rtc_device, &first_register, 1, data, length, RTC_TIMEOUT_MS);
        if (error == ESP_OK) return true;
        if (attempt + 1 < RTC_RETRY_COUNT) retry_pause();
    }
    ESP_LOGW(TAG, "RTC read at register 0x%02x failed: %s", first_register, esp_err_to_name(error));
    return false;
}

static bool rtc_write_registers(uint8_t first_register, const uint8_t *data, size_t length)
{
    if (!s_rtc_device || !data || length == 0 || length > 7) return false;

    uint8_t request[8] = { first_register };
    for (size_t i = 0; i < length; ++i) request[i + 1] = data[i];

    esp_err_t error = ESP_FAIL;
    for (unsigned attempt = 0; attempt < RTC_RETRY_COUNT; ++attempt) {
        error = i2c_master_transmit(s_rtc_device, request, length + 1, RTC_TIMEOUT_MS);
        if (error == ESP_OK) return true;
        if (attempt + 1 < RTC_RETRY_COUNT) retry_pause();
    }
    ESP_LOGW(TAG, "RTC write at register 0x%02x failed: %s", first_register, esp_err_to_name(error));
    return false;
}

static uint8_t to_bcd(unsigned value)
{
    return (uint8_t)(((value / 10) << 4) | (value % 10));
}

static bool from_bcd(uint8_t value, unsigned max_value, unsigned *out)
{
    const unsigned tens = value >> 4;
    const unsigned ones = value & 0x0f;
    if (tens > 9 || ones > 9) return false;
    const unsigned decoded = tens * 10 + ones;
    if (decoded > max_value) return false;
    *out = decoded;
    return true;
}

/* The RTC stores two year digits. This driver deliberately supports 2000–2099. */
static void civil_from_unix_days(int64_t unix_days, int *year, unsigned *month, unsigned *day)
{
    int64_t z = unix_days + 719468;
    const int64_t era = z / 146097;
    const unsigned day_of_era = (unsigned)(z - era * 146097);
    const unsigned year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    int civil_year = (int)year_of_era + (int)(era * 400);
    const unsigned day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    const unsigned month_prime = (5 * day_of_year + 2) / 153;
    *day = day_of_year - (153 * month_prime + 2) / 5 + 1;
    *month = (unsigned)((int)month_prime + (month_prime < 10 ? 3 : -9));
    civil_year += *month <= 2;
    *year = civil_year;
}

static int64_t unix_days_from_civil(int year, unsigned month, unsigned day)
{
    const int adjusted_year = year - (month <= 2);
    const int era = adjusted_year / 400;
    const unsigned year_of_era = (unsigned)(adjusted_year - era * 400);
    const unsigned month_prime = (unsigned)((int)month + (month > 2 ? -3 : 9));
    const unsigned day_of_year = (153 * month_prime + 2) / 5 + day - 1;
    const unsigned day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return (int64_t)era * 146097 + day_of_era - 719468;
}

static bool leap_year(int year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static unsigned days_in_month(int year, unsigned month)
{
    static const uint8_t lengths[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1 || month > 12) return 0;
    if (month == 2 && leap_year(year)) return 29;
    return lengths[month - 1];
}

static bool unix_to_rtc_fields(int64_t unix_seconds, uint8_t fields[7])
{
    const int64_t first_supported = INT64_C(946684800);  /* 2000-01-01 00:00:00 UTC */
    const int64_t last_supported = INT64_C(4102444799);  /* 2099-12-31 23:59:59 UTC */
    if (unix_seconds < first_supported || unix_seconds > last_supported) return false;

    const int64_t unix_days = unix_seconds / 86400;
    const unsigned seconds_of_day = (unsigned)(unix_seconds % 86400);
    int year;
    unsigned month, day;
    civil_from_unix_days(unix_days, &year, &month, &day);

    const unsigned hour = seconds_of_day / 3600;
    const unsigned minute = (seconds_of_day / 60) % 60;
    const unsigned second = seconds_of_day % 60;
    const unsigned weekday = (unsigned)((unix_days + 4) % 7); /* Sunday = 0 */
    fields[0] = to_bcd(second);
    fields[1] = to_bcd(minute);
    fields[2] = to_bcd(hour);
    fields[3] = to_bcd(day);
    fields[4] = (uint8_t)weekday;
    fields[5] = to_bcd(month);
    fields[6] = to_bcd((unsigned)(year - 2000));
    return true;
}

static bool rtc_fields_to_unix(const uint8_t fields[7], bool twelve_hour_mode, int64_t *unix_seconds)
{
    unsigned second, minute, hour, day, month, year;
    if (fields[0] & RTC_SECONDS_OS) return false;
    if (!from_bcd(fields[0] & 0x7f, 59, &second)) return false;
    if (!from_bcd(fields[1] & 0x7f, 59, &minute)) return false;
    if (twelve_hour_mode) {
        const uint8_t encoded_hour = fields[2];
        if (!from_bcd(encoded_hour & 0x1f, 12, &hour) || hour == 0) return false;
        const bool pm = (encoded_hour & 0x20) != 0;
        if (pm && hour != 12) hour += 12;
        if (!pm && hour == 12) hour = 0;
    } else if (!from_bcd(fields[2] & 0x3f, 23, &hour)) {
        return false;
    }
    if (!from_bcd(fields[3] & 0x3f, 31, &day) || day == 0) return false;
    if ((fields[4] & 0x07) > 6) return false;
    if (!from_bcd(fields[5] & 0x1f, 12, &month) || month == 0) return false;
    if (!from_bcd(fields[6], 99, &year)) return false;
    const int full_year = 2000 + (int)year;
    if (day > days_in_month(full_year, month)) return false;

    *unix_seconds = unix_days_from_civil(full_year, month, day) * 86400
        + (int64_t)hour * 3600 + (int64_t)minute * 60 + second;
    return true;
}

static bool rtc_read_locked(int64_t *unix_seconds)
{
    uint8_t control;
    uint8_t fields[7];
    if (!unix_seconds || !rtc_read_registers(RTC_REGISTER_CONTROL_1, &control, 1)) return false;
    if ((control & (RTC_CONTROL_EXT_TEST | RTC_CONTROL_STOP)) != 0) return false;
    if (!rtc_read_registers(RTC_REGISTER_SECONDS, fields, sizeof(fields))) return false;
    return rtc_fields_to_unix(fields, (control & RTC_CONTROL_12_24) != 0, unix_seconds);
}
#endif

#if LP_MEDIA_HAS_SD
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

enum { SD_CS = GPIO_NUM_4, SD_SPI_HOST = SPI2_HOST };
static const char *SD_MOUNT_POINT = "/lpstore";
static sdmmc_card_t *s_sd_card;
#endif

void lp_media_init(void)
{
#if LP_MEDIA_HAS_RTC || LP_MEDIA_HAS_SD
    if (s_media_lock == NULL) s_media_lock = xSemaphoreCreateMutex();
    if (s_media_lock == NULL) {
        ESP_LOGE(TAG, "media lock allocation failed");
        return;
    }
#endif

#if LP_MEDIA_HAS_RTC
    if (s_rtc_device) return;
    esp_err_t error = i2c_master_get_bus_handle(I2C_NUM_0, &s_i2c_bus);
    if (error != ESP_OK || !s_i2c_bus) {
        ESP_LOGW(TAG, "Waveshare 1.69 I2C bus is unavailable");
        return;
    }

    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = RTC_ADDRESS,
        .scl_speed_hz = 400000,
    };
    error = i2c_master_bus_add_device(s_i2c_bus, &config, &s_rtc_device);
    if (error != ESP_OK) {
        s_rtc_device = NULL;
        ESP_LOGW(TAG, "PCF85063 RTC unavailable: %s", esp_err_to_name(error));
    }
#endif
}

bool lp_media_rtc_read(int64_t *unix_seconds)
{
#if LP_MEDIA_HAS_RTC
    if (!unix_seconds || !s_rtc_device || !s_media_lock) return false;
    (void)xSemaphoreTake(s_media_lock, portMAX_DELAY);
    const bool success = rtc_read_locked(unix_seconds);
    (void)xSemaphoreGive(s_media_lock);
    return success;
#else
    (void)unix_seconds;
    return false;
#endif
}

bool lp_media_rtc_write(int64_t unix_seconds)
{
#if LP_MEDIA_HAS_RTC
    uint8_t fields[7];
    if (!unix_to_rtc_fields(unix_seconds, fields) || !s_rtc_device || !s_media_lock) return false;

    (void)xSemaphoreTake(s_media_lock, portMAX_DELAY);
    uint8_t control;
    bool success = rtc_read_registers(RTC_REGISTER_CONTROL_1, &control, 1);
    if (success) {
        const uint8_t normal_control = control & (uint8_t)~(RTC_CONTROL_EXT_TEST | RTC_CONTROL_STOP | RTC_CONTROL_12_24);
        const uint8_t stopped_control = normal_control | RTC_CONTROL_STOP;
        success = rtc_write_registers(RTC_REGISTER_CONTROL_1, &stopped_control, 1);
        if (success) success = rtc_write_registers(RTC_REGISTER_SECONDS, fields, sizeof(fields));
        if (!rtc_write_registers(RTC_REGISTER_CONTROL_1, &normal_control, 1)) success = false;
        if (success) {
            int64_t verified_seconds;
            success = rtc_read_locked(&verified_seconds) && verified_seconds >= unix_seconds &&
                      verified_seconds <= unix_seconds + 1;
        }
    }
    (void)xSemaphoreGive(s_media_lock);
    return success;
#else
    (void)unix_seconds;
    return false;
#endif
}

bool lp_media_sd_mount(void)
{
#if LP_MEDIA_HAS_SD
    if (!s_media_lock) return false;
    (void)xSemaphoreTake(s_media_lock, portMAX_DELAY);
    bool mounted = s_sd_card != NULL;
    if (!mounted) {
        sdmmc_host_t host = SDSPI_HOST_DEFAULT();
        host.slot = SD_SPI_HOST;
        host.max_freq_khz = 10000;
        sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
        slot.gpio_cs = SD_CS;
        slot.host_id = SD_SPI_HOST;
        const esp_vfs_fat_mount_config_t mount_config = {
            .format_if_mount_failed = false,
            .max_files = 4,
            .allocation_unit_size = 4096,
            .disk_status_check_enable = false,
            .use_one_fat = false,
        };
        const esp_err_t error = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &slot, &mount_config, &s_sd_card);
        mounted = error == ESP_OK && s_sd_card != NULL;
        if (!mounted) {
            s_sd_card = NULL;
            ESP_LOGW(TAG, "microSD mount at %s failed: %s", SD_MOUNT_POINT, esp_err_to_name(error));
        }
    }
    (void)xSemaphoreGive(s_media_lock);
    return mounted;
#else
    return false;
#endif
}

void lp_media_sd_unmount(void)
{
#if LP_MEDIA_HAS_SD
    if (!s_media_lock) return;
    (void)xSemaphoreTake(s_media_lock, portMAX_DELAY);
    if (s_sd_card) {
        const esp_err_t error = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_sd_card);
        if (error == ESP_OK) {
            s_sd_card = NULL;
        } else {
            ESP_LOGW(TAG, "microSD unmount failed: %s", esp_err_to_name(error));
        }
    }
    (void)xSemaphoreGive(s_media_lock);
#endif
}
