#include "satellites_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "board_audio.h"
#include "board_buttons.h"
#include "microwakeword.h"
#include "nvs_config.h"
#include "cJSON.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"

static const char *TAG = "satellites";

#define FW_VERSION "0.1.0"
#define MIC_CHUNK_SAMPLES 320
#define MAX_UTTERANCE_MS 30000
#define SILENCE_END_MS 800
#define SILENCE_ABS_MEAN 600     /* mean |sample| below this = silence (mic has 4x SW gain) */
#define SPEECH_ABS_MEAN 900      /* above this = speech started */
#define WAKE_TAIL_GRACE_MS 700   /* skip VAD for this long after wake (wake-phrase tail) */
#define NO_SPEECH_TIMEOUT_MS 5000 /* give up if nothing is said after the wake word */

static satellites_config_t s_cfg;
static esp_websocket_client_handle_t s_ws;
static int s_tts_rate = 24000;
static volatile bool s_listening;
static volatile bool s_listen_from_wake;
static volatile bool s_ws_connected;
static char s_device_id[DEVICE_ID_MAX];
static int64_t s_listen_started_us;
static int s_silent_chunks;
static bool s_heard_speech;
static bool s_wake_engine_started;
static esp_timer_handle_t s_wake_resume_timer;
static int64_t s_last_wake_us;
static volatile bool s_tts_pcm_ok;
static StreamBufferHandle_t s_play_sb;
static volatile bool s_tts_done_pending;
static uint8_t s_odd_byte;
static bool s_have_odd;
static uint32_t s_pb_bytes, s_pb_underruns, s_pb_overflow;

/* Playback task: decouples WebSocket RX from the I2S write so Wi-Fi jitter does not underrun the DMA. */
static void play_task(void *arg) {
    static uint8_t buf[2400];
    bool primed = false;
    for (;;) {
        if (!primed) {
            /* pre-buffer ~150 ms @24k before starting, or start if the reply is complete */
            if (xStreamBufferBytesAvailable(s_play_sb) < 7200 && !s_tts_done_pending) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            primed = true;
        }
        size_t n = xStreamBufferReceive(s_play_sb, buf, sizeof(buf), pdMS_TO_TICKS(60));
        if (n > 0) {
            board_audio_write_pcm(buf, n & ~1u);
            s_pb_bytes += n;
        } else {
            if (s_tts_done_pending) {
                static const int16_t sil[1200];
                board_audio_write_pcm(sil, sizeof(sil)); /* flush DMA tail before muting */
                board_audio_output_mute(true);
                board_set_led_mode(LED_IDLE);
                ESP_LOGI(TAG, "playback done bytes=%lu underruns=%lu overflow=%lu", (unsigned long)s_pb_bytes,
                         (unsigned long)s_pb_underruns, (unsigned long)s_pb_overflow);
                s_tts_done_pending = false;
                s_have_odd = false;
                primed = false;
            } else if (s_tts_pcm_ok) {
                s_pb_underruns++;
                ESP_LOGW(TAG, "playback underrun #%lu", (unsigned long)s_pb_underruns);
                primed = false; /* re-prime after underrun */
            }
        }
    }
}
static uint32_t s_listen_pcm_bytes;
static uint32_t s_listen_pcm_chunks;
static uint32_t s_listen_pcm_read_fail;
static uint32_t s_listen_pcm_send_fail;

#define WAKE_COOLDOWN_US 2500000
#define WAKE_ARM_DELAY_MS 3000

static void schedule_wake_resume(void);
static void arm_wake_task(void *arg);

static void ensure_device_id(void) {
    if (s_cfg.device_id[0]) {
        strncpy(s_device_id, s_cfg.device_id, sizeof(s_device_id) - 1);
        return;
    }
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_device_id, sizeof(s_device_id), "ws-%02x%02x%02x", mac[3], mac[4], mac[5]);
}

static esp_err_t ws_send_text(cJSON *root) {
    char *txt = cJSON_PrintUnformatted(root);
    if (!txt) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_websocket_client_send_text(s_ws, txt, strlen(txt), pdMS_TO_TICKS(2000));
    cJSON_free(txt);
    return err;
}

static void send_hello(void) {
    cJSON *h = cJSON_CreateObject();
    cJSON_AddStringToObject(h, "type", "device.hello");
    cJSON_AddStringToObject(h, "device_id", s_device_id);
    cJSON_AddStringToObject(h, "fw_version", FW_VERSION);
    cJSON *caps = cJSON_CreateArray();
    cJSON_AddItemToArray(caps, cJSON_CreateString("audio.in"));
    cJSON_AddItemToArray(caps, cJSON_CreateString("audio.out"));
    cJSON_AddItemToArray(caps, cJSON_CreateString("led.ring"));
    cJSON_AddItemToObject(h, "capabilities", caps);
    cJSON_AddNumberToObject(h, "mic_sample_rate", 16000);
    ws_send_text(h);
    cJSON_Delete(h);
}

static void handle_json(const char *data, int len) {
    cJSON *root = cJSON_ParseWithLength(data, len);
    if (!root) {
        return;
    }
    const cJSON *type = cJSON_GetObjectItem(root, "type");
    if (!cJSON_IsString(type)) {
        cJSON_Delete(root);
        return;
    }
  if (strcmp(type->valuestring, "hello.ok") == 0) {
        const cJSON *tts = cJSON_GetObjectItem(root, "tts");
        if (cJSON_IsObject(tts)) {
            const cJSON *sr = cJSON_GetObjectItem(tts, "sample_rate");
            if (cJSON_IsNumber(sr)) {
                s_tts_rate = sr->valueint;
            }
        }
        board_set_led_mode(LED_IDLE);
        board_audio_set_output_rate(s_tts_rate);
        ESP_LOGI(TAG, "hello.ok, TTS %d Hz", s_tts_rate);
        if (!s_wake_engine_started) {
            s_wake_engine_started = true;
            xTaskCreate(arm_wake_task, "wake_arm", 3072, NULL, 3, NULL);
        }
    } else if (strcmp(type->valuestring, "state") == 0) {
        const cJSON *st = cJSON_GetObjectItem(root, "state");
        if (cJSON_IsString(st) && !s_listening) {
            /* Red "listening" ring is owned locally (wake/PTT); ignore server listening. */
            if (strcmp(st->valuestring, "listening") == 0) {
                ESP_LOGD(TAG, "ignore server state:listening (not capturing locally)");
            } else if (strcmp(st->valuestring, "thinking") == 0) {
                board_set_led_mode(LED_THINKING);
            } else if (strcmp(st->valuestring, "speaking") == 0) {
                board_set_led_mode(LED_SPEAKING);
            } else if (strcmp(st->valuestring, "idle") == 0) {
                board_set_led_mode(LED_IDLE);
            }
        }
    } else if (strcmp(type->valuestring, "tts.sentence") == 0) {
        const cJSON *sr = cJSON_GetObjectItem(root, "sample_rate");
        if (cJSON_IsNumber(sr)) {
            s_tts_rate = sr->valueint;
        }
        if (!s_listening) {
            board_set_led_mode(LED_SPEAKING);
        }
        if (s_tts_done_pending) {
            s_tts_done_pending = false;
        }
        if (!s_tts_pcm_ok) {
            s_pb_bytes = s_pb_underruns = s_pb_overflow = 0;
            board_audio_output_mute(false);
        }
        s_tts_pcm_ok = true;
    } else if (strcmp(type->valuestring, "tts.done") == 0) {
        s_tts_pcm_ok = false;
        s_tts_done_pending = true; /* play_task mutes after the queue drains */
    }
    cJSON_Delete(root);
}

static void ws_event(void *handler, const char *base, int32_t id, void *data) {
    esp_websocket_event_data_t *ev = (esp_websocket_event_data_t *)data;
    switch (id) {
        case WEBSOCKET_EVENT_CONNECTED:
            s_ws_connected = true;
            ESP_LOGI(TAG, "WebSocket connected");
            if (!s_listening) {
                board_set_led_mode(LED_IDLE);
            }
            send_hello();
            break;
        case WEBSOCKET_EVENT_DISCONNECTED:
            s_ws_connected = false;
            if (s_listening) {
                s_listening = false;
                schedule_wake_resume(); /* otherwise the wake engine stays paused forever */
            }
            ESP_LOGW(TAG, "WebSocket disconnected");
            board_set_led_mode(LED_THINKING);
            break;
        case WEBSOCKET_EVENT_DATA: {
            uint8_t opc = ev->op_code & 0x0F;
            if (opc == WS_TRANSPORT_OPCODES_TEXT && ev->data_len > 0) {
                handle_json(ev->data_ptr, ev->data_len);
            } else if (opc == WS_TRANSPORT_OPCODES_BINARY && ev->data_len > 0) {
                if (s_tts_pcm_ok) {
                    {
                        static int64_t last_us;
                        int64_t now = esp_timer_get_time();
                        if (ev->payload_offset == 0) {
                            if (last_us && now - last_us > 150000 && now - last_us < 5000000) {
                                ESP_LOGW(TAG, "pcm gap %d ms (queued=%u B, frame=%d B)", (int)((now - last_us) / 1000),
                                         (unsigned)xStreamBufferBytesAvailable(s_play_sb), (int)ev->payload_len);
                            }
                            last_us = now;
                        }
                    }
                    const uint8_t *p = (const uint8_t *)ev->data_ptr;
                    size_t len = ev->data_len;
                    if (s_have_odd) { /* keep 16-bit alignment across fragments */
                        uint8_t pair[2] = {s_odd_byte, p[0]};
                        xStreamBufferSend(s_play_sb, pair, 2, pdMS_TO_TICKS(500));
                        p++; len--; s_have_odd = false;
                    }
                    if (len & 1) { s_odd_byte = p[len - 1]; s_have_odd = true; len--; }
                    if (len && xStreamBufferSend(s_play_sb, p, len, pdMS_TO_TICKS(2000)) != len) {
                        s_pb_overflow++;
                    }
                } else {
                    ESP_LOGD(TAG, "drop %d B PCM (no tts.sentence yet)", ev->data_len);
                }
            }
            break;
        }
        default:
            break;
    }
}

static void start_listen(bool from_wake) {
    if (!s_ws_connected || s_listening) {
        return;
    }
    s_listening = true;
    s_listen_from_wake = from_wake;
    s_listen_started_us = esp_timer_get_time();
    s_silent_chunks = 0;
    s_listen_pcm_bytes = 0;
    s_listen_pcm_chunks = 0;
    s_listen_pcm_read_fail = 0;
    s_listen_pcm_send_fail = 0;
    microwakeword_set_paused(true);
    board_set_led_mode(LED_LISTENING);
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "listen.start");
    ws_send_text(m);
    cJSON_Delete(m);
    ESP_LOGI(TAG, "listen.start (%s)", from_wake ? "wake" : "ptt");
}

static void stop_listen(void) {
    if (!s_listening) {
        return;
    }
    s_listening = false;
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "listen.stop");
    ws_send_text(m);
    cJSON_Delete(m);
    board_set_led_mode(LED_IDLE);
    schedule_wake_resume();
    ESP_LOGI(TAG, "listen.stop pcm_bytes=%lu chunks=%lu read_fail=%lu send_fail=%lu",
             (unsigned long)s_listen_pcm_bytes, (unsigned long)s_listen_pcm_chunks,
             (unsigned long)s_listen_pcm_read_fail, (unsigned long)s_listen_pcm_send_fail);
}

static void wake_resume_timer_cb(void *arg) {
    (void)arg;
    microwakeword_set_paused(false);
    ESP_LOGD(TAG, "wake engine resumed");
}

static void schedule_wake_resume(void) {
    if (!s_wake_resume_timer) {
        const esp_timer_create_args_t args = {
            .callback = wake_resume_timer_cb,
            .name = "wake_resume",
        };
        ESP_ERROR_CHECK(esp_timer_create(&args, &s_wake_resume_timer));
    }
    esp_timer_stop(s_wake_resume_timer);
    esp_timer_start_once(s_wake_resume_timer, WAKE_COOLDOWN_US);
}

static void arm_wake_task(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(WAKE_ARM_DELAY_MS));
    if (!s_listening) {
        board_set_led_mode(LED_IDLE);
    }
    microwakeword_start(board_audio_read_pcm, wake_triggered);
    ESP_LOGI(TAG, "wake engine armed after hello.ok");
    vTaskDelete(NULL);
}

void wake_triggered(void) {
    int64_t now = esp_timer_get_time();
    if (now - s_last_wake_us < WAKE_COOLDOWN_US) {
        ESP_LOGD(TAG, "wake ignored (cooldown)");
        return;
    }
    if (s_listening) {
        return;
    }
    s_last_wake_us = now;
    ESP_LOGI(TAG, "wake word detected");
    start_listen(true);
}

static int pcm_abs_mean(const int16_t *buf, size_t n) {
    int64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        sum += abs(buf[i]);
    }
    return (int)(sum / (int64_t)n);
}

static void mic_stream_task(void *arg) {
    int16_t buf[MIC_CHUNK_SAMPLES];
    const int silent_need = SILENCE_END_MS / 20;
    while (true) {
        if (s_listening && s_ws_connected) {
            int64_t elapsed_ms = (esp_timer_get_time() - s_listen_started_us) / 1000;
            if (elapsed_ms >= MAX_UTTERANCE_MS) {
                stop_listen();
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            if (board_audio_read_pcm(buf, MIC_CHUNK_SAMPLES) == 0) {
                const int pcm_bytes = MIC_CHUNK_SAMPLES * (int)sizeof(int16_t);
                int sent = esp_websocket_client_send_bin(s_ws, (const char *)buf, pcm_bytes, pdMS_TO_TICKS(500));
                if (sent == pcm_bytes) {
                    s_listen_pcm_bytes += (uint32_t)pcm_bytes;
                    s_listen_pcm_chunks++;
                } else {
                    s_listen_pcm_send_fail++;
                    if (s_listen_pcm_send_fail <= 3) {
                        ESP_LOGW(TAG, "WS bin send %d (want %d)", sent, pcm_bytes);
                    }
                }
                if (s_listen_from_wake) {
                    int mean = pcm_abs_mean(buf, MIC_CHUNK_SAMPLES);
                    static int dbg_c;
                    if (++dbg_c % 10 == 0) {
                        ESP_LOGI(TAG, "vad mean=%d speech=%d silent=%d", mean, s_heard_speech, s_silent_chunks);
                    }
                    if (elapsed_ms < WAKE_TAIL_GRACE_MS) {
                        /* ignore the tail of the wake phrase itself */
                    } else if (mean >= SPEECH_ABS_MEAN) {
                        s_heard_speech = true;
                        s_silent_chunks = 0;
                    } else if (s_heard_speech) {
                        if (mean < SILENCE_ABS_MEAN) {
                            if (++s_silent_chunks >= silent_need) {
                                stop_listen();
                            }
                        } else {
                            s_silent_chunks = 0;
                        }
                    } else if (elapsed_ms >= NO_SPEECH_TIMEOUT_MS) {
                        ESP_LOGW(TAG, "no speech after wake, stopping");
                        stop_listen();
                    }
                }
            } else {
                s_listen_pcm_read_fail++;
                if (s_listen_pcm_read_fail <= 3) {
                    ESP_LOGW(TAG, "mic read failed while listening");
                }
            }
            taskYIELD();
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

static void apply_volume_delta(int delta, bool beep_feedback) {
    int v = (int)board_audio_get_volume() + delta;
    if (v < BOARD_AUDIO_VOL_MIN) {
        v = BOARD_AUDIO_VOL_MIN;
    }
    if (v > BOARD_AUDIO_VOL_MAX) {
        v = BOARD_AUDIO_VOL_MAX;
    }
    board_audio_set_volume((uint8_t)v);
    nvs_spk_volume_save((uint8_t)v);
    if (beep_feedback) {
        board_audio_play_beep_hz(523, 200);
    }
    ESP_LOGI(TAG, "speaker volume %d%s", v, beep_feedback ? "" : " (live TTS)");
}

static void volume_task(void *arg) {
    bool was2 = false;
    bool was3 = false;
    while (true) {
        bool k2 = board_button_key2_down();
        bool k3 = board_button_key3_down();
        if (!s_listening) {
            const bool beep = !s_tts_pcm_ok;
            if (k2 && !was2) {
                vTaskDelay(pdMS_TO_TICKS(60));
                if (board_button_key2_down()) {
                    apply_volume_delta(-BOARD_AUDIO_VOL_STEP, beep);
                }
            } else if (k3 && !was3) {
                vTaskDelay(pdMS_TO_TICKS(60));
                if (board_button_key3_down()) {
                    apply_volume_delta(BOARD_AUDIO_VOL_STEP, beep);
                }
            }
        }
        was2 = k2;
        was3 = k3;
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

static void ptt_task(void *arg) {
    bool was_down = false;
    while (true) {
        bool down = board_button_key1_down();
        if (down && !was_down) {
            vTaskDelay(pdMS_TO_TICKS(80));
            if (board_button_key1_down()) {
                ESP_LOGI(TAG, "PTT pressed");
                start_listen(false);
            }
        } else if (!down && was_down) {
            if (s_listening && !s_listen_from_wake) {
                stop_listen();
            }
        }
        was_down = down;
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

static void heartbeat_task(void *arg) {
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(20000));
        if (!s_ws_connected) {
            continue;
        }
        cJSON *hb = cJSON_CreateObject();
        cJSON_AddStringToObject(hb, "type", "heartbeat");
        ws_send_text(hb);
        cJSON_Delete(hb);
    }
}

static void connect_ws(void) {
    char uri[256];
    if (s_cfg.token[0] != '\0') {
        snprintf(uri, sizeof(uri), "ws://%s:%u/satellites/ws?device_id=%s&token=%s", s_cfg.srv_host, s_cfg.srv_port,
                 s_device_id, s_cfg.token);
    } else {
        snprintf(uri, sizeof(uri), "ws://%s:%u/satellites/ws?device_id=%s", s_cfg.srv_host, s_cfg.srv_port, s_device_id);
    }

    esp_websocket_client_config_t wscfg = {
        .uri = uri,
        .reconnect_timeout_ms = 1000,
        .network_timeout_ms = 10000,
        .buffer_size = 4096,
    };
    s_ws = esp_websocket_client_init(&wscfg);
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event, NULL);
    esp_websocket_client_start(s_ws);
    ESP_LOGI(TAG, "Connecting %s", uri);
}

void satellites_app_start(const satellites_config_t *cfg) {
    memcpy(&s_cfg, cfg, sizeof(s_cfg));
    ensure_device_id();
    board_audio_init();
    {
        uint8_t vol = BOARD_AUDIO_VOL_DEFAULT;
        nvs_spk_volume_load(&vol);
        board_audio_set_volume(vol);
        ESP_LOGI(TAG, "speaker volume %u (step %d)", (unsigned)vol, BOARD_AUDIO_VOL_STEP);
    }
    board_buttons_init();
    esp_wifi_set_ps(WIFI_PS_NONE); /* modem sleep adds RX jitter -> audio gaps */
    {
        StaticStreamBuffer_t *st = heap_caps_malloc(sizeof(StaticStreamBuffer_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        uint8_t *mem = heap_caps_malloc(96001, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!st || !mem) {
            ESP_LOGE(TAG, "playback buffer alloc failed");
            return;
        }
        s_play_sb = xStreamBufferCreateStatic(96000, 1, mem, st);
    }
    xTaskCreate(play_task, "play", 4096, NULL, 6, NULL);

    if (s_cfg.srv_host[0] == '\0') {
        ESP_LOGE(TAG, "srv_host empty — re-open portal and set Mac LAN IP");
        board_set_led_mode(LED_ERROR);
        return;
    }

    connect_ws();
    board_set_led_mode(LED_IDLE);
    xTaskCreate(mic_stream_task, "mic", 4096, NULL, 5, NULL);
    xTaskCreate(ptt_task, "ptt", 3072, NULL, 4, NULL);
    xTaskCreate(volume_task, "vol", 4096, NULL, 4, NULL);
    xTaskCreate(heartbeat_task, "hb", 3072, NULL, 3, NULL);
}