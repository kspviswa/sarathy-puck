#include "board.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "nvs_config.h"
#include "nvs_flash.h"
#include "satellites_app.h"
#include "wifi_provision.h"

static const char *TAG = "satellites";

void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    board_init();

    if (board_boot_requests_provision()) {
        ESP_LOGW(TAG, "BOOT held: clearing Wi-Fi NVS and starting portal");
        nvs_config_clear_wifi();
        wifi_provision_run_portal();
    }

    satellites_config_t cfg;
    nvs_config_load(&cfg);
    nvs_config_migrate_legacy_server(&cfg);

    if (!nvs_config_has_wifi(&cfg)) {
        ESP_LOGI(TAG, "No Wi-Fi in NVS — starting setup portal");
        wifi_provision_run_portal();
    }

    if (!wifi_sta_connect(&cfg, 60)) {
        ESP_LOGW(TAG, "STA failed — setup portal (Wi-Fi NVS kept)");
        wifi_provision_run_portal();
    }

    satellites_app_start(&cfg);
}