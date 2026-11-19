#include "streaming_model.h"

#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/micro/schema/schema_generated.h>

namespace mww {

static const char *TAG = "mww";
/* JSON tensor_arena_size is sized for ESPHome's allocator; this TFLM build needs a little more. */
static constexpr size_t ARENA_SLACK = 4096;

bool register_streaming_ops(tflite::MicroMutableOpResolver<20> &op_resolver) {
  return op_resolver.AddCallOnce() == kTfLiteOk && op_resolver.AddVarHandle() == kTfLiteOk &&
         op_resolver.AddReshape() == kTfLiteOk && op_resolver.AddReadVariable() == kTfLiteOk &&
         op_resolver.AddStridedSlice() == kTfLiteOk && op_resolver.AddConcatenation() == kTfLiteOk &&
         op_resolver.AddAssignVariable() == kTfLiteOk && op_resolver.AddConv2D() == kTfLiteOk &&
         op_resolver.AddMul() == kTfLiteOk && op_resolver.AddAdd() == kTfLiteOk && op_resolver.AddMean() == kTfLiteOk &&
         op_resolver.AddFullyConnected() == kTfLiteOk && op_resolver.AddLogistic() == kTfLiteOk &&
         op_resolver.AddQuantize() == kTfLiteOk && op_resolver.AddDepthwiseConv2D() == kTfLiteOk &&
         op_resolver.AddAveragePool2D() == kTfLiteOk && op_resolver.AddMaxPool2D() == kTfLiteOk &&
         op_resolver.AddPad() == kTfLiteOk && op_resolver.AddPack() == kTfLiteOk &&
         op_resolver.AddSplitV() == kTfLiteOk;
}

void WakeWordModel::log_model_config() {
  ESP_LOGI(TAG, "Wake word '%s' cutoff %.3f window %u arena %u", wake_word_.c_str(), probability_cutoff_,
           (unsigned)sliding_window_size_, (unsigned)tensor_arena_size_);
}

bool StreamingModel::load_model(tflite::MicroMutableOpResolver<20> &op_resolver) {
  if (tensor_arena_ == nullptr) {
    tensor_arena_ =
        (uint8_t *)heap_caps_malloc(tensor_arena_size_ + ARENA_SLACK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tensor_arena_ == nullptr) {
      tensor_arena_ = (uint8_t *)heap_caps_malloc(tensor_arena_size_ + ARENA_SLACK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (tensor_arena_ == nullptr) {
      ESP_LOGE(TAG, "tensor arena alloc failed");
      return false;
    }
  }

  if (var_arena_ == nullptr) {
    var_arena_ = (uint8_t *)heap_caps_malloc(STREAMING_MODEL_VARIABLE_ARENA_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (var_arena_ == nullptr) {
      return false;
    }
    ma_ = tflite::MicroAllocator::Create(var_arena_, STREAMING_MODEL_VARIABLE_ARENA_SIZE);
    mrv_ = tflite::MicroResourceVariables::Create(ma_, 20);
  }

  const tflite::Model *model = tflite::GetModel(model_start_);
  if (model->version() != TFLITE_SCHEMA_VERSION) {
    ESP_LOGE(TAG, "unsupported model schema");
    return false;
  }

  if (interpreter_ == nullptr) {
    interpreter_ = std::unique_ptr<tflite::MicroInterpreter>(
        new tflite::MicroInterpreter(model, op_resolver, tensor_arena_, tensor_arena_size_ + ARENA_SLACK, mrv_));
    if (interpreter_->AllocateTensors() != kTfLiteOk) {
      ESP_LOGE(TAG, "AllocateTensors failed");
      return false;
    }

    ESP_LOGI(TAG, "arena used %u of %u bytes", (unsigned)interpreter_->arena_used_bytes(),
             (unsigned)(tensor_arena_size_ + ARENA_SLACK));
    TfLiteTensor *input = interpreter_->input(0);
    if ((input->dims->size != 3) || (input->dims->data[0] != 1) ||
        (input->dims->data[2] != PREPROCESSOR_FEATURE_SIZE)) {
      ESP_LOGE(TAG, "bad input dims");
      return false;
    }
    if (input->type != kTfLiteInt8) {
      ESP_LOGE(TAG, "input not int8");
      return false;
    }

    TfLiteTensor *output = interpreter_->output(0);
    if (output->type != kTfLiteUInt8) {
      ESP_LOGE(TAG, "output not uint8");
      return false;
    }
  }
  return true;
}

void StreamingModel::unload_model() {
  interpreter_.reset();
  if (tensor_arena_) {
    heap_caps_free(tensor_arena_);
    tensor_arena_ = nullptr;
  }
  if (var_arena_) {
    heap_caps_free(var_arena_);
    var_arena_ = nullptr;
    ma_ = nullptr;
    mrv_ = nullptr;
  }
}

bool StreamingModel::perform_streaming_inference(const int8_t features[PREPROCESSOR_FEATURE_SIZE]) {
  if (!interpreter_) {
    return false;
  }
  TfLiteTensor *input = interpreter_->input(0);
  std::memmove((int8_t *)tflite::GetTensorData<int8_t>(input) + PREPROCESSOR_FEATURE_SIZE * current_stride_step_, features,
               PREPROCESSOR_FEATURE_SIZE);
  ++current_stride_step_;

  uint8_t stride = input->dims->data[1];
  if (current_stride_step_ < stride) {
    return true;
  }
  current_stride_step_ = 0;

  if (interpreter_->Invoke() != kTfLiteOk) {
    ESP_LOGW(TAG, "invoke failed");
    return false;
  }

  TfLiteTensor *output = interpreter_->output(0);
  ++last_n_index_;
  if (last_n_index_ == sliding_window_size_) {
    last_n_index_ = 0;
  }
  recent_streaming_probabilities_[last_n_index_] = output->data.uint8[0];
  return true;
}

void StreamingModel::reset_probabilities() {
  std::fill(recent_streaming_probabilities_.begin(), recent_streaming_probabilities_.end(), 0);
}

WakeWordModel::WakeWordModel(const uint8_t *model_start, float probability_cutoff, size_t sliding_window_average_size,
                             const std::string &wake_word, size_t tensor_arena_size) {
  model_start_ = model_start;
  probability_cutoff_ = probability_cutoff;
  sliding_window_size_ = sliding_window_average_size;
  recent_streaming_probabilities_.assign(sliding_window_average_size, 0);
  wake_word_ = wake_word;
  tensor_arena_size_ = tensor_arena_size;
}

bool WakeWordModel::determine_detected() {
  uint32_t sum = 0;
  for (auto prob : recent_streaming_probabilities_) {
    sum += prob;
  }
  float sliding_window_average = static_cast<float>(sum) / static_cast<float>(255 * sliding_window_size_);
  last_average_ = sliding_window_average;
  if (sliding_window_average > probability_cutoff_) {
    ESP_LOGI(TAG, "'%s' detected (avg %.3f)", wake_word_.c_str(), sliding_window_average);
    return true;
  }
  return false;
}

}  // namespace mww