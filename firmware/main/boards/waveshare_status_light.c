#include "waveshare_status_light.h"

#include "driver/rmt_tx.h"

// Waveshare ESP32-C5-LCD-1.47 uses an RGB-order WS2812B on GPIO8.
static rmt_channel_handle_t channel;
static rmt_encoder_handle_t encoder;
static rmt_symbol_word_t symbols[25];
static uint32_t last = UINT32_MAX;

esp_err_t lp_waveshare_light_init(void) {
    const rmt_tx_channel_config_t tx = {
        .gpio_num = 8, .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10000000,
        .mem_block_symbols = 48, .trans_queue_depth = 1,
    };
    const rmt_copy_encoder_config_t copy = {};
    esp_err_t status = rmt_new_tx_channel(&tx, &channel);
    if (status != ESP_OK) return status;
    status = rmt_new_copy_encoder(&copy, &encoder);
    if (status == ESP_OK) status = rmt_enable(channel);
    if (status != ESP_OK) {
        if (encoder) rmt_del_encoder(encoder);
        rmt_del_channel(channel);
        encoder = NULL;
        channel = NULL;
    }
    return status;
}

void lp_waveshare_light_set(uint32_t rgb) {
    if (!channel || rgb == last || rmt_tx_wait_all_done(channel, 0) != ESP_OK) return;
    // The encoder borrows this buffer until transmission completes.
    for (unsigned i = 0; i < 24; ++i) {
        const bool one = (rgb >> (23 - i)) & 1;
        symbols[i] = (rmt_symbol_word_t){
            .level0 = 1, .duration0 = one ? 9 : 3,
            .level1 = 0, .duration1 = one ? 3 : 9,
        };
    }
    // Two low phases keep the latch low for 300 us.
    symbols[24] = (rmt_symbol_word_t){ .duration0 = 1500, .duration1 = 1500 };
    const rmt_transmit_config_t tx = { .flags.queue_nonblocking = true };
    if (rmt_transmit(channel, encoder, symbols, sizeof(symbols), &tx) == ESP_OK) last = rgb;
}
