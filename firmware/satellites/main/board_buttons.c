#include "board_buttons.h"

#include "board_audio.h"
#include "esp_log.h"

static const char *TAG = "board_buttons";

#define TCA9555_ADDR 0x20
#define TCA_INPUT_P1 0x01
/* Waveshare KEY1 = EXIO9 = TCA9555 port1 bit1 (see docs pinout). Active low. */
#define KEY1_BIT (1u << 1)

void board_buttons_init(void) {
    uint8_t in = 0xff;
    if (board_i2c_read_reg(TCA9555_ADDR, TCA_INPUT_P1, &in) == 0) {
        ESP_LOGI(TAG, "Key1 EXIO9 port1=0x%02x (%s)", in, board_button_key1_down() ? "DOWN" : "up");
    } else {
        ESP_LOGW(TAG, "Key1 read failed");
    }
}

bool board_button_key1_down(void) {
    uint8_t in = 0xff;
    if (board_i2c_read_reg(TCA9555_ADDR, TCA_INPUT_P1, &in) != 0) {
        return false;
    }
    return (in & KEY1_BIT) == 0;
}