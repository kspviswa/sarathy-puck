#include "nvs_config.h"

#include <string.h>

#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "nvs_cfg";

bool nvs_config_load(satellites_config_t *out) {
    memset(out, 0, sizeof(*out));
    out->srv_port = 18790;
    strncpy(out->srv_host, "192.168.0.18", sizeof(out->srv_host) - 1);
    strncpy(out->device_id, "puck1", sizeof(out->device_id) - 1);
    /* token left empty unless the server requires ?token= */

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }

    size_t len = sizeof(out->wifi_ssid);
    nvs_get_str(h, NVS_KEY_WIFI_SSID, out->wifi_ssid, &len);
    len = sizeof(out->wifi_pass);
    nvs_get_str(h, NVS_KEY_WIFI_PASS, out->wifi_pass, &len);
    len = sizeof(out->srv_host);
    nvs_get_str(h, NVS_KEY_SRV_HOST, out->srv_host, &len);
    nvs_get_u16(h, NVS_KEY_SRV_PORT, &out->srv_port);
    len = sizeof(out->token);
    nvs_get_str(h, NVS_KEY_TOKEN, out->token, &len);
    len = sizeof(out->device_id);
    nvs_get_str(h, NVS_KEY_DEVICE_ID, out->device_id, &len);
    nvs_close(h);
    return true;
}

bool nvs_config_migrate_legacy_server(satellites_config_t *cfg) {
    if (!cfg) {
        return false;
    }
    bool changed = false;
    if (strcmp(cfg->srv_host, "192.168.0.56") == 0 || cfg->srv_port == 18792) {
        strncpy(cfg->srv_host, "192.168.0.18", sizeof(cfg->srv_host) - 1);
        cfg->srv_port = 18790;
        changed = true;
    }
    if (strncmp(cfg->device_id, "ws-", 3) == 0 || cfg->device_id[0] == '\0') {
        strncpy(cfg->device_id, "puck1", sizeof(cfg->device_id) - 1);
        changed = true;
    }
    if (strcmp(cfg->token, "dev-token") == 0) {
        cfg->token[0] = '\0';
        changed = true;
    }
    if (!changed) {
        return false;
    }
    if (nvs_config_save(cfg)) {
        ESP_LOGI(TAG, "server NVS → %s:%u id=%s", cfg->srv_host, (unsigned)cfg->srv_port, cfg->device_id);
        return true;
    }
    return false;
}

bool nvs_config_save(const satellites_config_t *cfg) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs open failed");
        return false;
    }

    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(h, NVS_KEY_WIFI_SSID, cfg->wifi_ssid));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(h, NVS_KEY_WIFI_PASS, cfg->wifi_pass));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(h, NVS_KEY_SRV_HOST, cfg->srv_host));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_u16(h, NVS_KEY_SRV_PORT, cfg->srv_port));
    if (cfg->token[0]) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(h, NVS_KEY_TOKEN, cfg->token));
    } else {
        nvs_erase_key(h, NVS_KEY_TOKEN);
    }
    if (cfg->device_id[0]) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(h, NVS_KEY_DEVICE_ID, cfg->device_id));
    }
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

bool nvs_config_has_wifi(const satellites_config_t *cfg) {
    return cfg->wifi_ssid[0] != '\0';
}

void nvs_config_clear_wifi(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_erase_key(h, NVS_KEY_WIFI_SSID);
    nvs_erase_key(h, NVS_KEY_WIFI_PASS);
    nvs_commit(h);
    nvs_close(h);
}

bool nvs_spk_volume_load(uint8_t *out) {
    if (!out) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        *out = 65;
        return false;
    }
    uint8_t v = 65;
    esp_err_t err = nvs_get_u8(h, NVS_KEY_SPK_VOL, &v);
    nvs_close(h);
    if (err != ESP_OK) {
        *out = 65;
        return false;
    }
    *out = v;
    return true;
}

bool nvs_spk_volume_save(uint8_t vol) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_u8(h, NVS_KEY_SPK_VOL, vol);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK;
}