#pragma once

#include <stdbool.h>

/** TCA9555 KEY1..3 = EXIO9..11 (Waveshare pinout), active low. */
void board_buttons_init(void);
bool board_button_key1_down(void);
bool board_button_key2_down(void);
bool board_button_key3_down(void);