#pragma once

#include <stdbool.h>

/** TCA9555 user Key1 (EXIO9 / port1 bit1), active low. */
void board_buttons_init(void);
bool board_button_key1_down(void);