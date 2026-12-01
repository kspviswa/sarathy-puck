#include "board_buttons.h"

#include "board_audio.h"
#include "esp_log.h"

static const char *TAG = "board_buttons";

#define TCA9555_ADDR 0x20
#define TCA_INPUT_P1 0x01
/* Waveshare KEY1..3 = EXIO9..11 = TCA9555 port1 bits 1..3 (active low). */
#define KEY1_BIT (1u << 1)
#define KEY2_BIT (1u << 2)
#define KEY3_BIT (1u << 3)

static int read_port1(uint8_t *in) {
    if (!in) {
        return -1;
    }
    if (board_i2c_read_reg(TCA9555_ADDR, TCA_INPUT_P1, in) != 0) {
        return -1;
    }
    return 0;
}

static bool key_bit_down(uint8_t in, uint8_t bit) { return (in & bit) == 0; }

void board_buttons_init(void) {
    uint8_t in = 0xff;
    if (read_port1(&in) == 0) {
        ESP_LOGI(TAG, "port1=0x%02x KEY1=%d KEY2=%d KEY3=%d", in, key_bit_down(in, KEY1_BIT),
                 key_bit_down(in, KEY2_BIT), key_bit_down(in, KEY3_BIT));
    } else {
        ESP_LOGW(TAG, "TCA9555 read failed");
    }
}

bool board_button_key1_down(void) {
    uint8_t in = 0xff;
    if (read_port1(&in) != 0) {
        return false;
    }
    return key_bit_down(in, KEY1_BIT);
}

bool board_button_key2_down(void) {
    uint8_t in = 0xff;
    if (read_port1(&in) != 0) {
        return false;
    }
    return key_bit_down(in, KEY2_BIT);
}

bool board_button_key3_down(void) {
    uint8_t in = 0xff;
    if (read_port1(&in) != 0) {
        return false;
    }
    return key_bit_down(in, KEY3_BIT);
}