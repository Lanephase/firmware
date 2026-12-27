#include "ui/display.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_LP_FEATURE_STATUS_LIGHT
#include "waveshare_status_light.h"
#endif

static const char *TAG = "waveshare-ui";
#if CONFIG_LP_BOARD_WAVESHARE_LCD_147
// https://github.com/waveshareteam/esp32-c5-lcd-1.47
enum {
    WIDTH = 172, HEIGHT = 320, DRAW_ROWS = 8, X_GAP = 34, Y_GAP = 0,
    LCD_CS = 23, LCD_CLK = 7, LCD_MOSI = 6, LCD_DC = 24, LCD_BL = 10,
    LCD_RST = 26, KEY = 28, SD_CS = 4, SD_MISO = 5,
};
static bool key_down(void) { return gpio_get_level(KEY) == 0; }
#else
enum {
    X_GAP = 0, Y_GAP = 20, LCD_RST = GPIO_NUM_NC,
    WIDTH = 240, HEIGHT = 280, DRAW_ROWS = 16,
    LCD_CS = 27, LCD_CLK = 23, LCD_MOSI = 7, LCD_DC = 24, LCD_BL = 26,
    I2C_SDA = 8, I2C_SCL = 9, TOUCH_INT = 5,
    EXPANDER_ADDR = 0x20, EXPANDER_OUTPUT = 1, EXPANDER_CONFIG = 3,
    SHARED_RESET = 1 << 1,
};

/* The TCA9554 P1 resets both devices. Preserve every other expander pin. */
static esp_err_t reset_display(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = EXPANDER_ADDR, .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t dev;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &dev), TAG, "expander");
    const uint8_t output_reg = EXPANDER_OUTPUT, direction_reg = EXPANDER_CONFIG;
    uint8_t output, direction;
    esp_err_t ret;
    ESP_GOTO_ON_ERROR(i2c_master_transmit_receive(dev, &output_reg, 1, &output, 1, 50), done, TAG, "output");
    ESP_GOTO_ON_ERROR(i2c_master_transmit_receive(dev, &direction_reg, 1, &direction, 1, 50), done, TAG, "direction");
    const uint8_t low[] = { EXPANDER_OUTPUT, output & ~SHARED_RESET };
    const uint8_t high[] = { EXPANDER_OUTPUT, output | SHARED_RESET };
    const uint8_t drive[] = { EXPANDER_CONFIG, direction & ~SHARED_RESET };
    ESP_GOTO_ON_ERROR(i2c_master_transmit(dev, low, sizeof(low), 50), done, TAG, "reset latch");
    ESP_GOTO_ON_ERROR(i2c_master_transmit(dev, drive, sizeof(drive), 50), done, TAG, "reset assert");
    vTaskDelay(pdMS_TO_TICKS(200));
    ret = i2c_master_transmit(dev, high, sizeof(high), 50);
    vTaskDelay(pdMS_TO_TICKS(200));
done:
    (void)i2c_master_bus_rm_device(dev);
    return ret;
}

static lv_indev_t *attach_touch(i2c_master_bus_handle_t bus, lv_display_t *display)
{
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t handle = NULL;
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    io_config.scl_speed_hz = 400000;
    const esp_lcd_touch_config_t config = {
        .x_max = WIDTH, .y_max = HEIGHT, .rst_gpio_num = GPIO_NUM_NC, .int_gpio_num = TOUCH_INT,
    };
    if (esp_lcd_new_panel_io_i2c(bus, &io_config, &io) != ESP_OK) return NULL;
    if (esp_lcd_touch_new_i2c_cst816s(io, &config, &handle) == ESP_OK) {
        const lvgl_port_touch_cfg_t input = { .disp = display, .handle = handle };
        lv_indev_t *touch = lvgl_port_add_touch(&input);
        if (touch) return touch;
        (void)esp_lcd_touch_del(handle);
    }
    (void)esp_lcd_panel_io_del(io);
    return NULL;
}

#endif

static void set_brightness(uint8_t percent)
{
    (void)ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)percent * 255 / 100);
    (void)ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static bool setup_brightness(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = LCD_BL, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0,
    };
    return ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&channel) == ESP_OK;
}

esp_err_t lp_ui_board_init(lp_ui_display_t *out)
{
#if CONFIG_LP_BOARD_WAVESHARE_TOUCH_169
    const i2c_master_bus_config_t i2c_config = {
        .i2c_port = I2C_NUM_0, .sda_io_num = I2C_SDA, .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
#endif
#if CONFIG_LP_BOARD_WAVESHARE_LCD_147
    // The microSD slot shares the SPI wires. Leave the card deselected.
    ESP_RETURN_ON_ERROR(gpio_set_direction(SD_CS, GPIO_MODE_OUTPUT), TAG, "SD CS");
    ESP_RETURN_ON_ERROR(gpio_set_level(SD_CS, 1), TAG, "SD idle");
    const gpio_config_t key = {
        .pin_bit_mask = 1ULL << KEY, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&key), TAG, "BOOT key");
#endif
    const spi_bus_config_t spi_config = {
        .mosi_io_num = LCD_MOSI,
#if CONFIG_LP_BOARD_WAVESHARE_LCD_147
        .miso_io_num = SD_MISO,
#else
        .miso_io_num = GPIO_NUM_NC,
#endif
        .sclk_io_num = LCD_CLK,
        .quadwp_io_num = GPIO_NUM_NC, .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = WIDTH * DRAW_ROWS * 2,
    };
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = LCD_CS, .dc_gpio_num = LCD_DC, .pclk_hz = 40000000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .trans_queue_depth = 2,
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16,
    };
    esp_err_t ret;
    i2c_master_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    lv_display_t *display = NULL;
    bool spi = false, port = false;
    const gpio_config_t backlight = { .pin_bit_mask = 1ULL << LCD_BL, .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_config(&backlight), TAG, "backlight");
    gpio_set_level(LCD_BL, 0);
#if CONFIG_LP_BOARD_WAVESHARE_TOUCH_169
    ESP_GOTO_ON_ERROR(i2c_new_master_bus(&i2c_config, &bus), fail, TAG, "I2C");
    ESP_GOTO_ON_ERROR(reset_display(bus), fail, TAG, "shared reset");
#endif
    ESP_GOTO_ON_ERROR(spi_bus_initialize(SPI2_HOST, &spi_config, SPI_DMA_CH_AUTO), fail, TAG, "SPI");
    spi = true;
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &io), fail, TAG, "panel IO");
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_config, &panel), fail, TAG, "ST7789");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(panel), fail, TAG, "panel reset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "panel init");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_invert_color(panel, true), fail, TAG, "invert");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_set_gap(panel, X_GAP, Y_GAP), fail, TAG, "panel offset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), fail, TAG, "panel on");

    lvgl_port_cfg_t port_config = ESP_LVGL_PORT_INIT_CONFIG();
    port_config.task_priority = 2;
    ESP_GOTO_ON_ERROR(lvgl_port_init(&port_config), fail, TAG, "LVGL");
    port = true;
    const lvgl_port_display_cfg_t display_config = {
        .io_handle = io, .panel_handle = panel, .buffer_size = WIDTH * DRAW_ROWS,
        .hres = WIDTH, .vres = HEIGHT, .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = { .buff_dma = true, .swap_bytes = true },
    };
    display = lvgl_port_add_disp(&display_config);
    ESP_GOTO_ON_FALSE(display, ESP_ERR_NO_MEM, fail, TAG, "draw buffer");
    *out = (lp_ui_display_t){
        .display = display,
#if CONFIG_LP_BOARD_WAVESHARE_TOUCH_169
        .corner_inset = 12, .touch = attach_touch(bus, display), .board_name = "C5 Touch 1.69",
#else
        .board_name = "C5 LCD 1.47", .key_down = key_down,
#endif
    };
    if (setup_brightness()) {
        out->set_brightness = set_brightness;
    } else {
        gpio_config(&backlight);
        gpio_set_level(LCD_BL, 1);
    }
#if CONFIG_LP_FEATURE_STATUS_LIGHT
    const esp_err_t light = lp_waveshare_light_init();
    if (light == ESP_OK) {
        out->set_status_light = lp_waveshare_light_set;
        lp_waveshare_light_set(0);
    } else {
        ESP_LOGW(TAG, "RGB status light unavailable: %s", esp_err_to_name(light));
    }
#endif
    return ESP_OK;

fail:
    if (display) lvgl_port_remove_disp(display);
    if (port) lvgl_port_deinit();
    if (panel) esp_lcd_panel_del(panel);
    if (io) esp_lcd_panel_io_del(io);
    if (spi) spi_bus_free(SPI2_HOST);
    if (bus) i2c_del_master_bus(bus);
    gpio_reset_pin(LCD_BL);
    return ret;
}
