#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <cstddef>
#include "dsp_config.h"

typedef struct {
    int predicted_class;
    float confidence;
    float margin;
    bool accepted;
    float scores[KWS_NUM_CLASSES];
    int64_t quantize_us;
    int64_t invoke_us;
} kws_inference_result_t;

bool inference_init(void);
kws_inference_result_t inference_run(const float *mfcc_59x13);
void inference_reset_history(void);
size_t inference_get_arena_used(void);
size_t inference_get_arena_total(void);

