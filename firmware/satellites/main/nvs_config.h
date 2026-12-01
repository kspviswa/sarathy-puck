#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NVS_NS "sat_cfg"
#define NVS_KEY_WIFI_SSID "wifi_ssid"
#define NVS_KEY_WIFI_PASS "wifi_pass"
#define NVS_KEY_SRV_HOST "srv_host"
#define NVS_KEY_SRV_PORT "srv_port"
#define NVS_KEY_TOKEN "token"
#define NVS_KEY_DEVICE_ID "device_id"
#define NVS_KEY_SPK_VOL "spk_vol"

#define WIFI_SSID_MAX 32
#define WIFI_PASS_MAX 64
#define HOST_MAX 64
#define TOKEN_MAX 64
#define DEVICE_ID_MAX 40

typedef struct {
    char wifi_ssid[WIFI_SSID_MAX];
    char wifi_pass[WIFI_PASS_MAX];
    char srv_host[HOST_MAX];
    uint16_t srv_port;
    char token[TOKEN_MAX];
    char device_id[DEVICE_ID_MAX];
} satellites_config_t;

bool nvs_config_load(satellites_config_t *out);
/** Rewrites mock / lab server NVS to current firmware defaults (keeps Wi-Fi). */
bool nvs_config_migrate_legacy_server(satellites_config_t *cfg);
bool nvs_config_save(const satellites_config_t *cfg);
bool nvs_config_has_wifi(const satellites_config_t *cfg);
void nvs_config_clear_wifi(void);

/** Local speaker level 0–100 (default 65 if unset). */
bool nvs_spk_volume_load(uint8_t *out);
bool nvs_spk_volume_save(uint8_t vol);