#include "wifi_provision.h"

#include <string.h>

#include "board.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_prov";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

static EventGroupHandle_t s_wifi_eg;
static httpd_handle_t s_httpd;
static char s_ap_ssid[32];
static bool s_wifi_inited;

static const char *PORTAL_HTML =
    "<!DOCTYPE html><html><head><meta charset=utf-8><meta name=viewport content=\"width=device-width,"
    "initial-scale=1\"><title>Satellites setup</title>"
    "<style>body{font-family:system-ui;max-width:28rem;margin:2rem auto;padding:0 1rem}"
    "input,button{width:100%;padding:.6rem;margin:.35rem 0;box-sizing:border-box}"
    "label{font-size:.85rem;color:#444}</style></head><body>"
    "<h1>Satellites</h1><p>Join this AP only for setup. Save to restart on your Wi-Fi (2.4 GHz).</p>"
    "<form method=POST action=/save>"
    "<label>Wi-Fi SSID</label><input name=ssid required maxlength=32>"
    "<label>Wi-Fi password</label><input name=pass type=password maxlength=64>"
    "<label>Satellites server host</label><input name=host value=192.168.0.18 placeholder=192.168.0.x maxlength=63>"
    "<label>Server port</label><input name=port type=number value=18790>"
    "<label>Device ID</label><input name=device_id value=puck1 maxlength=39>"
    "<label>Token (optional)</label><input name=token placeholder=omit if server has no token maxlength=63>"
    "<button type=submit>Save &amp; restart</button></form>"
    "<p><small>Portal: http://192.168.4.1</small></p></body></html>";

void wifi_netif_init_once(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
}

static void url_decode_inplace(char *s) {
    char *src = s;
    char *dst = s;
    while (*src) {
        if (*src == '+') {
            *dst++ = ' ';
            src++;
        } else if (*src == '%' && src[1] && src[2]) {
            char hex[3] = {src[1], src[2], 0};
            *dst++ = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = 0;
}

static bool form_value(const char *body, const char *key, char *out, size_t out_len) {
    char needle[32];
    snprintf(needle, sizeof(needle), "%s=", key);
    const char *p = strstr(body, needle);
    if (!p) {
        out[0] = 0;
        return false;
    }
    p += strlen(needle);
    size_t i = 0;
    while (*p && *p != '&' && i + 1 < out_len) {
        out[i++] = *p++;
    }
    out[i] = 0;
    url_decode_inplace(out);
    return true;
}

static esp_err_t root_get(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, PORTAL_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t favicon_get(httpd_req_t *req) {
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, NULL);
    return ESP_FAIL;
}

static esp_err_t save_post(httpd_req_t *req) {
    char body[512];
    int total = req->content_len;
    if (total < 0 || total >= (int)sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body too large");
        return ESP_FAIL;
    }
    int received = httpd_req_recv(req, body, total);
    if (received <= 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv");
        return ESP_FAIL;
    }
    body[received] = 0;

    satellites_config_t cfg;
    nvs_config_load(&cfg);
    form_value(body, "ssid", cfg.wifi_ssid, sizeof(cfg.wifi_ssid));
    form_value(body, "pass", cfg.wifi_pass, sizeof(cfg.wifi_pass));
    form_value(body, "host", cfg.srv_host, sizeof(cfg.srv_host));
    char portbuf[8];
    if (form_value(body, "port", portbuf, sizeof(portbuf)) && portbuf[0]) {
        cfg.srv_port = (uint16_t)atoi(portbuf);
    }
    form_value(body, "token", cfg.token, sizeof(cfg.token));
    form_value(body, "device_id", cfg.device_id, sizeof(cfg.device_id));

    if (!nvs_config_save(&cfg)) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "nvs");
        return ESP_FAIL;
    }

    const char *ok =
        "<html><body><h2>Saved</h2><p>Restarting… join your Wi-Fi and wait for the ring to go dim green.</p></body></html>";
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, ok, HTTPD_RESP_USE_STRLEN);

    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

static void start_httpd(void) {
    if (s_httpd) {
        return;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.lru_purge_enable = true;
    ESP_ERROR_CHECK(httpd_start(&s_httpd, &config));

    httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = root_get};
    httpd_uri_t fav = {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get};
    httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = save_post};
    httpd_register_uri_handler(s_httpd, &root);
    httpd_register_uri_handler(s_httpd, &fav);
    httpd_register_uri_handler(s_httpd, &save);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_wifi_eg) {
            xEventGroupSetBits(s_wifi_eg, WIFI_FAIL_BIT);
        }
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (s_wifi_eg) {
            xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
        }
    }
}

static void make_ap_ssid(void) {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "Satellites-%02X%02X", mac[4], mac[5]);
}

static void wifi_deinit_for_mode_switch(void) {
    if (!s_wifi_inited) {
        return;
    }
    esp_wifi_stop();
    esp_wifi_deinit();
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler);
    s_wifi_inited = false;
}

void wifi_provision_run_portal(void) {
    board_set_led_mode(LED_PROVISIONING);
    make_ap_ssid();
    wifi_netif_init_once();
    wifi_deinit_for_mode_switch();

    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    s_wifi_inited = true;

    wifi_config_t ap_config = {0};
    strncpy((char *)ap_config.ap.ssid, s_ap_ssid, sizeof(ap_config.ap.ssid) - 1);
    ap_config.ap.ssid_len = strlen(s_ap_ssid);
    ap_config.ap.channel = 6;
    ap_config.ap.max_connection = 4;
    ap_config.ap.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    start_httpd();
    ESP_LOGI(TAG, "AP '%s' — open http://192.168.4.1 on your phone", s_ap_ssid);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

bool wifi_sta_connect(const satellites_config_t *cfg, int timeout_sec) {
    if (!s_wifi_eg) {
        s_wifi_eg = xEventGroupCreate();
    }
    wifi_netif_init_once();
    wifi_deinit_for_mode_switch();

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    s_wifi_inited = true;

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, cfg->wifi_ssid, sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, cfg->wifi_pass, sizeof(wcfg.sta.password) - 1);
    wcfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(s_wifi_eg, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_sec * 1000));

    if (bits & WIFI_CONNECTED_BIT) {
        board_set_led_mode(LED_IDLE);
        ESP_LOGI(TAG, "Wi-Fi connected");
        return true;
    }

    ESP_LOGW(TAG, "Wi-Fi connect failed");
    board_set_led_mode(LED_ERROR);
    return false;
}