#include "board_audio.h"

#include <math.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "board_audio";

#define I2S_MCLK GPIO_NUM_12
#define I2S_BCLK GPIO_NUM_13
#define I2S_WS GPIO_NUM_14
#define I2S_DOUT GPIO_NUM_16
#define I2S_DIN GPIO_NUM_15

/* ES7210 + ES8311 share one I2S bus — rates must match (see xiaozhi waveshare board). */
#define I2S_HW_RATE 24000
#define MIC_RATE 16000
#define MIC_GAIN_DB 30.0f

static i2c_master_bus_handle_t s_i2c;
static i2s_chan_handle_t s_tx;
static i2s_chan_handle_t s_rx;
static esp_codec_dev_handle_t s_out;
static esp_codec_dev_handle_t s_in;
static int s_out_rate = I2S_HW_RATE;
static uint8_t s_out_vol = BOARD_AUDIO_VOL_DEFAULT;
static bool s_out_muted = true;
static SemaphoreHandle_t s_mic_mtx;
/* Largest uplink frame: 320 @ 16 kHz -> 480 @ 24 kHz */
static int16_t s_hw_read_buf[512];

static void reopen_mic_locked(void);

static size_t mic_samples_to_hw(size_t mic_samples) { return mic_samples * 3 / 2; }

#define MIC_SW_GAIN 4
/* 24k -> 16k: causal 3-tap low-pass, then linear interpolation (3 in -> 2 out), plus software gain. */
static void downsample_24k_to_16k(const int16_t *in, int16_t *out, size_t out_samples) {
    static int32_t x1, x2; /* previous two input samples */
    const size_t n_in = out_samples * 3 / 2;
    int32_t sm[n_in];
    for (size_t j = 0; j < n_in; j++) {
        int32_t x0 = in[j];
        sm[j] = (x2 + 2 * x1 + x0) / 4;
        x2 = x1;
        x1 = x0;
    }
    for (size_t i = 0; i < out_samples; i++) {
        size_t j = (i * 3) / 2;
        int32_t v = (i & 1) ? (sm[j] + sm[j + 1 < n_in ? j + 1 : j]) / 2 : sm[j];
        v *= MIC_SW_GAIN;
        out[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
    }
}

static esp_err_t i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val) {
    i2c_master_dev_handle_t dev;
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &dev_cfg, &dev), TAG, "add");
    uint8_t data[2] = {reg, val};
    esp_err_t ret = i2c_master_transmit(dev, data, sizeof(data), 1000);
    i2c_master_bus_rm_device(dev);
    return ret;
}

int board_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val) {
    if (!s_i2c || !val) {
        return -1;
    }
    i2c_master_dev_handle_t dev;
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(s_i2c, &dev_cfg, &dev) != ESP_OK) {
        return -1;
    }
    esp_err_t ret = i2c_master_transmit_receive(dev, &reg, 1, val, 1, 1000);
    i2c_master_bus_rm_device(dev);
    return (ret == ESP_OK) ? 0 : -1;
}

static esp_err_t init_duplex_i2s(void) {
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
    };
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx, &s_rx), TAG, "i2s ch");

    i2s_std_config_t std_cfg = {
        .clk_cfg =
            {
                .sample_rate_hz = (uint32_t)s_out_rate,
                .clk_src = I2S_CLK_SRC_DEFAULT,
                .mclk_multiple = I2S_MCLK_MULTIPLE_256,
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                .slot_mode = I2S_SLOT_MODE_MONO,
                .slot_mask = I2S_STD_SLOT_LEFT,
                .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
                .ws_pol = false,
                .bit_shift = true,
                .left_align = true,
            },
        .gpio_cfg = {.mclk = I2S_MCLK, .bclk = I2S_BCLK, .ws = I2S_WS, .dout = I2S_DOUT, .din = I2S_GPIO_UNUSED},
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std_cfg), TAG, "i2s tx std");

    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg =
            {
                .sample_rate_hz = I2S_HW_RATE,
                .clk_src = I2S_CLK_SRC_DEFAULT,
                .mclk_multiple = I2S_MCLK_MULTIPLE_256,
                .bclk_div = 8,
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                .slot_mode = I2S_SLOT_MODE_STEREO,
                .slot_mask = (i2s_tdm_slot_mask_t)(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
                .ws_width = I2S_TDM_AUTO_WS_WIDTH,
                .ws_pol = false,
                .bit_shift = true,
                .left_align = false,
                .skip_mask = false,
                .total_slot = I2S_TDM_AUTO_SLOT_NUM,
            },
        .gpio_cfg = {.mclk = I2S_MCLK, .bclk = I2S_BCLK, .ws = I2S_WS, .dout = I2S_GPIO_UNUSED, .din = I2S_DIN},
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_tdm_mode(s_rx, &tdm_cfg), TAG, "i2s rx tdm");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "tx en");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_rx), TAG, "rx en");
    return ESP_OK;
}

void board_audio_init(void) {
    s_mic_mtx = xSemaphoreCreateMutex();
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_11,
        .scl_io_num = GPIO_NUM_10,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &s_i2c));
    ESP_ERROR_CHECK_WITHOUT_ABORT(i2c_write_reg(0x20, 0x03, 0x01));
    ESP_ERROR_CHECK_WITHOUT_ABORT(i2c_write_reg(0x20, 0x07, 0xFE));

    ESP_ERROR_CHECK(init_duplex_i2s());

    audio_codec_i2s_cfg_t i2s_if = {.port = I2S_NUM_0, .rx_handle = s_rx, .tx_handle = s_tx};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_if);

    audio_codec_i2c_cfg_t i2c_codec = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c};
    const audio_codec_ctrl_if_t *dac_ctrl = audio_codec_new_i2c_ctrl(&i2c_codec);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    es8311_codec_cfg_t es8311 = {
        .ctrl_if = dac_ctrl,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = GPIO_NUM_NC,
        .use_mclk = true,
    };
    const audio_codec_if_t *dac_if = es8311_codec_new(&es8311);
    esp_codec_dev_cfg_t out_cfg = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = dac_if, .data_if = data_if};
    s_out = esp_codec_dev_new(&out_cfg);
    esp_codec_dev_sample_info_t fs_out = {.bits_per_sample = 16, .channel = 1, .sample_rate = s_out_rate};
    ESP_ERROR_CHECK(esp_codec_dev_open(s_out, &fs_out));
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(s_out, s_out_vol));
    s_out_muted = true;
    ESP_ERROR_CHECK(esp_codec_dev_set_out_mute(s_out, true));

    i2c_codec.addr = ES7210_CODEC_DEFAULT_ADDR;
    const audio_codec_ctrl_if_t *adc_ctrl = audio_codec_new_i2c_ctrl(&i2c_codec);
    es7210_codec_cfg_t es7210 = {.ctrl_if = adc_ctrl, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2};
    const audio_codec_if_t *adc_if = es7210_codec_new(&es7210);
    esp_codec_dev_cfg_t in_cfg = {.dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = adc_if, .data_if = data_if};
    s_in = esp_codec_dev_new(&in_cfg);
    esp_codec_dev_sample_info_t fs_in = {
        .bits_per_sample = 16,
        .channel = 4,
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
        .sample_rate = I2S_HW_RATE,
    };
    ESP_ERROR_CHECK(esp_codec_dev_open(s_in, &fs_in));
    ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(s_in, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), MIC_GAIN_DB));

    ESP_LOGI(TAG, "Audio ready (I2S %d Hz, uplink %d Hz, speaker %d Hz)", I2S_HW_RATE, MIC_RATE, s_out_rate);
}

int board_audio_write_pcm(const void *data, size_t bytes) {
    if (!s_out) {
        return -1;
    }
    int n = esp_codec_dev_write(s_out, (void *)data, (int)bytes);
    return (n >= 0) ? 0 : -1;
}

int board_audio_read_pcm(int16_t *out, size_t samples) {
    if (!s_in || !out || samples == 0) {
        return -1;
    }
    const size_t hw_samples = mic_samples_to_hw(samples);
    if (hw_samples > sizeof(s_hw_read_buf) / sizeof(s_hw_read_buf[0])) {
        return -1;
    }
    if (s_mic_mtx && xSemaphoreTake(s_mic_mtx, pdMS_TO_TICKS(200)) != pdTRUE) {
        return -1;
    }
    const int hw_bytes = (int)(hw_samples * sizeof(int16_t));
    /* esp_codec_dev_read returns ESP_CODEC_DEV_OK (0) on success, NOT a byte count. */
    int got = (esp_codec_dev_read(s_in, s_hw_read_buf, hw_bytes) == ESP_CODEC_DEV_OK) ? hw_bytes : 0;
    if (s_mic_mtx) {
        xSemaphoreGive(s_mic_mtx);
    }
    if (got < hw_bytes) {
        ESP_LOGW(TAG, "mic read short %d/%d", got, hw_bytes);
        return -1;
    }
    downsample_24k_to_16k(s_hw_read_buf, out, samples);
    return 0;
}

static void reopen_mic_locked(void) {
    if (!s_in) {
        return;
    }
    esp_codec_dev_sample_info_t fs_in = {
        .bits_per_sample = 16,
        .channel = 4,
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
        .sample_rate = I2S_HW_RATE,
    };
    esp_codec_dev_close(s_in);
    esp_codec_dev_open(s_in, &fs_in);
    esp_codec_dev_set_in_channel_gain(s_in, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), MIC_GAIN_DB);
}

void board_audio_set_output_rate(int sample_rate_hz) {
    if (!s_out || sample_rate_hz <= 0 || sample_rate_hz == s_out_rate) {
        return;
    }
    if (sample_rate_hz != I2S_HW_RATE) {
        ESP_LOGW(TAG, "TTS %d Hz != I2S HW %d Hz — playback may need reinit", sample_rate_hz, I2S_HW_RATE);
    }
    s_out_rate = sample_rate_hz;
    esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 1, .sample_rate = s_out_rate};
    esp_codec_dev_close(s_out);
    esp_codec_dev_open(s_out, &fs);
    esp_codec_dev_set_out_vol(s_out, s_out_vol);
    esp_codec_dev_set_out_mute(s_out, s_out_muted);
    if (s_mic_mtx && xSemaphoreTake(s_mic_mtx, pdMS_TO_TICKS(500)) == pdTRUE) {
        reopen_mic_locked();
        xSemaphoreGive(s_mic_mtx);
    } else {
        reopen_mic_locked();
    }
}

void board_audio_output_mute(bool mute) {
    if (!s_out) {
        return;
    }
    s_out_muted = mute;
    esp_codec_dev_set_out_mute(s_out, mute);
    if (!mute) {
        esp_codec_dev_set_out_vol(s_out, s_out_vol);
    }
}

uint8_t board_audio_get_volume(void) { return s_out_vol; }

void board_audio_set_volume(uint8_t level) {
    if (level > BOARD_AUDIO_VOL_MAX) {
        level = BOARD_AUDIO_VOL_MAX;
    }
    s_out_vol = level;
    if (s_out && !s_out_muted) {
        esp_codec_dev_set_out_vol(s_out, s_out_vol);
    }
}

void board_audio_play_beep_hz(int freq_hz, int duration_ms) {
    if (!s_out || freq_hz <= 0 || duration_ms <= 0) {
        return;
    }
    const bool was_muted = s_out_muted;
    board_audio_output_mute(false);

    const int total = (s_out_rate * duration_ms) / 1000;
    int16_t chunk[240];
    const float amp = 0.22f * 32767.0f;
    int i = 0;
    while (i < total) {
        int n = total - i;
        if (n > (int)(sizeof(chunk) / sizeof(chunk[0]))) {
            n = (int)(sizeof(chunk) / sizeof(chunk[0]));
        }
        for (int j = 0; j < n; j++) {
            float t = (float)(i + j) / (float)s_out_rate;
            chunk[j] = (int16_t)(amp * sinf(2.0f * (float)M_PI * (float)freq_hz * t));
        }
        board_audio_write_pcm(chunk, (size_t)n * sizeof(int16_t));
        i += n;
    }
    int16_t sil[120];
    memset(sil, 0, sizeof(sil));
    board_audio_write_pcm(sil, sizeof(sil));

    if (was_muted) {
        board_audio_output_mute(true);
    }
}