#pragma once
#include <stdint.h>

void mfcc_init(void);

// Compute normalized (59, 13) MFCC features from 19,200 int16 PCM samples @ 16 kHz.
// Matches notebook: 80 Hz 2nd-order HPF -> Hann (400/320) -> 512 FFT ->
// 40 Mel (20..7600 Hz) -> log(1e-6) -> orthonormal DCT-II (13) ->
// per-window mean subtraction -> training mean/std normalization.
void mfcc_extract(const int16_t *pcm_19200, float *out_59x13);

