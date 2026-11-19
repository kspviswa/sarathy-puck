#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LED_PROVISIONING = 0,
    LED_IDLE,
    LED_LISTENING,
    LED_THINKING,
    LED_SPEAKING,
    LED_ERROR,
} board_led_mode_t;

void board_init(void);
void board_set_led_mode(board_led_mode_t mode);

/** Boot button (GPIO0) held low at boot → erase Wi-Fi NVS and force portal. */
bool board_boot_requests_provision(void);