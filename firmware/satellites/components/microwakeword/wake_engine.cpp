#include "microwakeword.h"

#include "preprocessor_settings.h"
#include "streaming_model.h"

#include <cstring>

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern "C" {
#include "tensorflow/lite/experimental/microfrontend/lib/frontend.h"
#include "tensorflow/lite/experimental/microfrontend/lib/frontend_util.h"
extern const uint8_t stream_state_internal_quant_tflite_start[] asm("_binary_stream_state_internal_quant_tflite_start");
extern const uint8_t stream_state_internal_quant_tflite_end[] asm("_binary_stream_state_internal_quant_tflite_end");
extern const uint8_t stream_state_internal_quant_json_start[] asm("_binary_stream_state_internal_quant_json_start");
extern const uint8_t stream_state_internal_quant_json_end[] asm("_binary_stream_state_internal_quant_json_end");
}

namespace {

static const char *TAG = "microwakeword";

static microwakeword_cb_t s_cb;
static microwakeword_read_fn s_read;
static volatile bool s_paused;
static volatile bool s_running;

static tflite::MicroMutableOpResolver<20> s_ops;
static mww::WakeWordModel *s_model;
static FrontendConfig s_frontend_cfg;
static FrontendState s_frontend_state;
static bool s_frontend_ok;
static int16_t *s_preproc_buf;
static uint16_t s_feature_step_ms = 10;
static int s_ignore_windows;
static const int MIN_SLICES_BEFORE_DETECTION = 74;

static bool parse_config(float *cutoff, size_t *window, size_t *arena, uint16_t *step_ms, char *wake_name,
                         size_t wake_name_len) {
  size_t len = (size_t)(stream_state_internal_quant_json_end - stream_state_internal_quant_json_start);
  char *txt = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!txt) {
    return false;
  }
  memcpy(txt, stream_state_internal_quant_json_start, len);
  txt[len] = '\0';
  cJSON *root = cJSON_Parse(txt);
  heap_caps_free(txt);
  if (!root) {
    return false;
  }
  const cJSON *micro = cJSON_GetObjectItem(root, "micro");
  if (!cJSON_IsObject(micro)) {
    cJSON_Delete(root);
    return false;
  }
  const cJSON *pc = cJSON_GetObjectItem(micro, "probability_cutoff");
  const cJSON *sw = cJSON_GetObjectItem(micro, "sliding_window_size");
  const cJSON *ta = cJSON_GetObjectItem(micro, "tensor_arena_size");
  const cJSON *fs = cJSON_GetObjectItem(micro, "feature_step_size");
  const cJSON *wn = cJSON_GetObjectItem(root, "wake_word");
  if (cJSON_IsString(wn) && wake_name && wake_name_len > 0) {
    strncpy(wake_name, wn->valuestring, wake_name_len - 1);
    wake_name[wake_name_len - 1] = '\0';
  }
  if (!cJSON_IsNumber(pc) || !cJSON_IsNumber(sw) || !cJSON_IsNumber(ta)) {
    cJSON_Delete(root);
    return false;
  }
  *cutoff = (float)pc->valuedouble;
  *window = (size_t)sw->valuedouble;
  *arena = (size_t)ta->valuedouble;
  if (cJSON_IsNumber(fs)) {
    *step_ms = (uint16_t)fs->valuedouble;
  }
  cJSON_Delete(root);
  return true;
}

static void setup_frontend(uint16_t feature_step_ms) {
  memset(&s_frontend_cfg, 0, sizeof(s_frontend_cfg));
  s_frontend_cfg.window.size_ms = mww::FEATURE_DURATION_MS;
  s_frontend_cfg.window.step_size_ms = feature_step_ms;
  s_frontend_cfg.filterbank.num_channels = mww::PREPROCESSOR_FEATURE_SIZE;
  s_frontend_cfg.filterbank.lower_band_limit = 125.0;
  s_frontend_cfg.filterbank.upper_band_limit = 7500.0;
  s_frontend_cfg.noise_reduction.smoothing_bits = 10;
  s_frontend_cfg.noise_reduction.even_smoothing = 0.025;
  s_frontend_cfg.noise_reduction.odd_smoothing = 0.06;
  s_frontend_cfg.noise_reduction.min_signal_remaining = 0.05;
  s_frontend_cfg.pcan_gain_control.enable_pcan = 1;
  s_frontend_cfg.pcan_gain_control.strength = 0.95;
  s_frontend_cfg.pcan_gain_control.offset = 80.0;
  s_frontend_cfg.pcan_gain_control.gain_bits = 21;
  s_frontend_cfg.log_scale.enable_log = 1;
  s_frontend_cfg.log_scale.scale_shift = 6;
  s_frontend_ok = FrontendPopulateState(&s_frontend_cfg, &s_frontend_state, mww::AUDIO_SAMPLE_FREQUENCY);
}

static bool generate_features(int16_t *audio, size_t sample_count, int8_t out[mww::PREPROCESSOR_FEATURE_SIZE]) {
  size_t num_read = 0;
  FrontendOutput fo =
      FrontendProcessSamples(&s_frontend_state, audio, sample_count, &num_read);
  if (fo.size != mww::PREPROCESSOR_FEATURE_SIZE) {
    return false;
  }
  constexpr int32_t value_scale = 256;
  constexpr int32_t value_div = 666;
  for (size_t i = 0; i < fo.size; ++i) {
    int32_t value = ((fo.values[i] * value_scale) + (value_div / 2)) / value_div;
    value -= 128;
    if (value < -128) {
      value = -128;
    }
    if (value > 127) {
      value = 127;
    }
    out[i] = (int8_t)value;
  }
  return true;
}

static void wake_task(void *) {
  const uint16_t samples_per_step = (uint16_t)(s_feature_step_ms * (mww::AUDIO_SAMPLE_FREQUENCY / 1000));
  ESP_LOGI(TAG, "task running, step %u ms (%u samples)", (unsigned)s_feature_step_ms, (unsigned)samples_per_step);

  while (s_running) {
    if (s_paused) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    int64_t t0 = esp_timer_get_time();
    if (!s_read || s_read(s_preproc_buf, samples_per_step) != 0) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    int8_t features[mww::PREPROCESSOR_FEATURE_SIZE];
    if (!generate_features(s_preproc_buf, samples_per_step, features)) {
      vTaskDelay(pdMS_TO_TICKS(s_feature_step_ms));
      continue;
    }

    s_model->perform_streaming_inference(features);
    if (s_ignore_windows < 0) {
      s_ignore_windows++;
    }
    if (s_ignore_windows < 0) {
      vTaskDelay(pdMS_TO_TICKS(s_feature_step_ms));
      continue;
    }

    if (s_model->determine_detected()) {
      ESP_LOGI(TAG, "wake hit");
      s_model->reset_probabilities();
      s_ignore_windows = -MIN_SLICES_BEFORE_DETECTION;
      if (s_cb) {
        s_cb();
      }
    }

    int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
    if (elapsed_ms < s_feature_step_ms) {
      vTaskDelay(pdMS_TO_TICKS(s_feature_step_ms - (uint32_t)elapsed_ms));
    }
  }
  vTaskDelete(nullptr);
}

}  // namespace

extern "C" void microwakeword_set_paused(bool paused) { s_paused = paused; }

extern "C" void microwakeword_start(microwakeword_read_fn read_pcm, microwakeword_cb_t on_detected) {
  s_read = read_pcm;
  s_cb = on_detected;
  s_paused = true;
  s_running = true;

  float cutoff = 0.85f;
  size_t window = 5;
  size_t arena = 30000;
  char wake_name[48] = "hey_sarathy";
  if (!parse_config(&cutoff, &window, &arena, &s_feature_step_ms, wake_name, sizeof(wake_name))) {
    ESP_LOGE(TAG, "bad wakeword json");
    return;
  }
  ESP_LOGI(TAG, "model %s cutoff %.3f", wake_name, cutoff);

  if (!mww::register_streaming_ops(s_ops)) {
    ESP_LOGE(TAG, "op register failed");
    return;
  }

  static mww::WakeWordModel model(stream_state_internal_quant_tflite_start, cutoff, window, wake_name, arena);
  s_model = &model;
  s_model->log_model_config();
  if (!s_model->load_model(s_ops)) {
    ESP_LOGE(TAG, "model load failed");
    return;
  }

  setup_frontend(s_feature_step_ms);
  if (!s_frontend_ok) {
    ESP_LOGE(TAG, "frontend init failed");
    return;
  }

  const uint16_t samples_per_step = (uint16_t)(s_feature_step_ms * (mww::AUDIO_SAMPLE_FREQUENCY / 1000));
  s_preproc_buf = (int16_t *)heap_caps_malloc(samples_per_step * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_preproc_buf) {
    s_preproc_buf = (int16_t *)heap_caps_malloc(samples_per_step * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  if (!s_preproc_buf) {
    ESP_LOGE(TAG, "preproc buffer alloc failed");
    return;
  }

  s_ignore_windows = -MIN_SLICES_BEFORE_DETECTION;
  s_paused = false;
  xTaskCreatePinnedToCore(wake_task, "mww", 12288, nullptr, 4, nullptr, 1);
  ESP_LOGI(TAG, "microWakeWord started");
}