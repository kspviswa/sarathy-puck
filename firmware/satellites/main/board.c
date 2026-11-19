#include "board.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"

static const char *TAG = "board";

#define LED_GPIO GPIO_NUM_38
#define LED_COUNT 7
#define BOOT_GPIO GPIO_NUM_0

static led_strip_handle_t s_strip;
static volatile board_led_mode_t s_led_mode = LED_PROVISIONING;

static void set_pixels(uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip) {
        return;
    }
    for (int i = 0; i < LED_COUNT; ++i) {
        led_strip_set_pixel(s_strip, i, r, g, b);
    }
    led_strip_refresh(s_strip);
}

static void led_task(void *arg) {
    bool pulse = false;
    while (true) {
        pulse = !pulse;
        switch (s_led_mode) {
            case LED_PROVISIONING:
                /* Blue pulse — not red (listening). */
                set_pixels(0, pulse ? 48 : 12, pulse ? 64 : 20);
                vTaskDelay(pdMS_TO_TICKS(300));
                break;
            case LED_LISTENING:
                set_pixels(pulse ? 80 : 16, 0, 0);
                vTaskDelay(pdMS_TO_TICKS(250));
                break;
            case LED_THINKING:
                set_pixels(0, 0, pulse ? 64 : 16);
                vTaskDelay(pdMS_TO_TICKS(350));
                break;
            case LED_SPEAKING:
                set_pixels(0, pulse ? 72 : 24, 0);
                vTaskDelay(pdMS_TO_TICKS(300));
                break;
            case LED_ERROR:
                set_pixels(pulse ? 80 : 20, 8, 0);
                vTaskDelay(pdMS_TO_TICKS(400));
                break;
            case LED_IDLE:
            default:
                set_pixels(0, 40, 0);
                vTaskDelay(pdMS_TO_TICKS(800));
                break;
        }
    }
}

void board_init(void) {
    gpio_config_t boot = {
        .pin_bit_mask = 1ULL << BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&boot));

    led_strip_config_t strip_cfg = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = LED_COUNT,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .led_model = LED_MODEL_WS2812,
    };
    led_strip_rmt_config_t rmt_cfg = {.resolution_hz = 10 * 1000 * 1000};
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip));
    led_strip_clear(s_strip);

    xTaskCreate(led_task, "led", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "board init OK");
}

void board_set_led_mode(board_led_mode_t mode) { s_led_mode = mode; }

bool board_boot_requests_provision(void) {
    vTaskDelay(pdMS_TO_TICKS(50));
    return gpio_get_level(BOOT_GPIO) == 0;
}