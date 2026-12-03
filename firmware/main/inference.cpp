#include "inference.h"
#include "model_data.h"
#include "dsp_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"

static const char *TAG = "TFLM_INFER";

#define TENSOR_ARENA_BYTES (52 * 1024)
alignas(16) static uint8_t s_tensor_arena[TENSOR_ARENA_BYTES];

static const tflite::Model *s_model = nullptr;
static tflite::MicroInterpreter *s_interpreter = nullptr;
static TfLiteTensor *s_input = nullptr;
static TfLiteTensor *s_output = nullptr;

// 3-prediction smoothing ring buffer
static float s_prob_hist[KWS_SMOOTHING][KWS_NUM_CLASSES];
static int s_hist_idx = 0;
static int s_hist_count = 0;

bool inference_init(void) {
    s_model = tflite::GetModel(g_kws_model_data);
    if (s_model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "Model schema %lu != %d", (unsigned long)s_model->version(), TFLITE_SCHEMA_VERSION);
        return false;
    }

    static tflite::MicroMutableOpResolver<7> resolver;
    resolver.AddConv2D();
    resolver.AddDepthwiseConv2D();
    resolver.AddAdd();
    resolver.AddMean();
    resolver.AddFullyConnected();
    resolver.AddSoftmax();
    resolver.AddQuantize();

    static tflite::MicroInterpreter static_interp(s_model, resolver, s_tensor_arena, TENSOR_ARENA_BYTES);
    s_interpreter = &static_interp;

    if (s_interpreter->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(TAG, "AllocateTensors() failed!");
        return false;
    }

    s_input = s_interpreter->input(0);
    s_output = s_interpreter->output(0);
    memset(s_prob_hist, 0, sizeof(s_prob_hist));
    s_hist_idx = 0;
    s_hist_count = 0;

    ESP_LOGI(TAG, "TFLM initialized (ESP-NN enabled). Arena used: %zu / %d bytes",
             s_interpreter->arena_used_bytes(), TENSOR_ARENA_BYTES);
    ESP_LOGI(TAG, "Input:  type=%d dims=[%d,%d,%d,%d]",
             s_input->type, s_input->dims->data[0], s_input->dims->data[1],
             s_input->dims->data[2], s_input->dims->data[3]);
    ESP_LOGI(TAG, "Output: type=%d dims=[%d,%d]",
             s_output->type, s_output->dims->data[0], s_output->dims->data[1]);
    return true;
}

kws_inference_result_t inference_run(const float *mfcc_59x13) {
    kws_inference_result_t res;
    memset(&res, 0, sizeof(res));
    res.predicted_class = 4;  // background

    if (!s_interpreter || !s_input || !s_output) return res;

    // 1. Quantize float MFCC -> int8
    int64_t tq0 = esp_timer_get_time();
    int8_t *in_data = s_input->data.int8;
    const int total = KWS_NUM_FRAMES * KWS_N_MFCC;
    const float inv_scale = 1.0f / KWS_INPUT_SCALE;
    for (int i = 0; i < total; i++) {
        float qf = roundf(mfcc_59x13[i] * inv_scale) + (float)KWS_INPUT_ZERO_POINT;
        if (qf < -128.0f) qf = -128.0f;
        if (qf > 127.0f) qf = 127.0f;
        in_data[i] = (int8_t)qf;
    }
    int64_t tq1 = esp_timer_get_time();
    res.quantize_us = tq1 - tq0;

    // 2. Invoke TFLite Micro
    int64_t ti0 = esp_timer_get_time();
    TfLiteStatus st = s_interpreter->Invoke();
    int64_t ti1 = esp_timer_get_time();
    res.invoke_us = ti1 - ti0;
    if (st != kTfLiteOk) {
        ESP_LOGE(TAG, "Invoke() failed");
        return res;
    }

    // 3. Dequantize output probabilities (model already ends with SOFTMAX)
    const int8_t *out_data = s_output->data.int8;
    float sum_p = 0.0f;
    for (int c = 0; c < KWS_NUM_CLASSES; c++) {
        float p = ((float)out_data[c] - (float)KWS_OUTPUT_ZERO_POINT) * KWS_OUTPUT_SCALE;
        if (p < 0.0f) p = 0.0f;
        if (p > 1.0f) p = 1.0f;
        s_prob_hist[s_hist_idx][c] = p;
        sum_p += p;
    }
    if (sum_p > 1e-6f) {
        for (int c = 0; c < KWS_NUM_CLASSES; c++) s_prob_hist[s_hist_idx][c] /= sum_p;
    }
    s_hist_idx = (s_hist_idx + 1) % KWS_SMOOTHING;
    if (s_hist_count < KWS_SMOOTHING) s_hist_count++;

    // 4. Average over smoothing window (3 predictions)
    for (int c = 0; c < KWS_NUM_CLASSES; c++) {
        float avg = 0.0f;
        for (int h = 0; h < s_hist_count; h++) avg += s_prob_hist[h][c];
        res.scores[c] = avg / (float)s_hist_count;
    }

    // 5. Top-1 and Top-2
    int best = 0;
    float p1 = res.scores[0], p2 = -1.0f;
    for (int c = 1; c < KWS_NUM_CLASSES; c++) {
        if (res.scores[c] > p1) {
            p2 = p1;
            p1 = res.scores[c];
            best = c;
        } else if (res.scores[c] > p2) {
            p2 = res.scores[c];
        }
    }

    res.predicted_class = best;
    res.confidence = p1;
    res.margin = p1 - p2;
    res.accepted = (s_hist_count >= KWS_SMOOTHING) &&
                   (best != 4) &&
                   (res.confidence >= KWS_CONF_THRESHOLD) &&
                   (res.margin >= KWS_MARGIN_THRESHOLD);
    return res;
}

void inference_reset_history(void) {
    memset(s_prob_hist, 0, sizeof(s_prob_hist));
    s_hist_idx = 0;
    s_hist_count = 0;
}

size_t inference_get_arena_used(void) {
    return s_interpreter ? s_interpreter->arena_used_bytes() : 0;
}

size_t inference_get_arena_total(void) {
    return TENSOR_ARENA_BYTES;
}

