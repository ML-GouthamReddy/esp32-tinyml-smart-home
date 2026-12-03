#include "mfcc.h"
#include "dsp_config.h"
#include "esp_dsp.h"
#include "esp_log.h"
#include <math.h>
#include <string.h>

static const char *TAG = "MFCC_DSP";

static float s_hann[KWS_WIN_LENGTH];
static float s_inv_std[KWS_N_MFCC];
static float s_hpf_frame[KWS_WIN_LENGTH];  // 1.6KB sliding HPF buffer (saves 75.2KB vs 19200 floats)
static float s_fft_buf[KWS_N_FFT * 2];  // Interleaved complex [re, im] for ESP-DSP
static float s_power[KWS_N_FFT / 2 + 1];
static float s_log_mel[KWS_N_MELS];

void mfcc_init(void) {
    // Initialize ESP-DSP radix-2 FFT tables
    esp_err_t err = dsps_fft2r_init_fc32(NULL, KWS_N_FFT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "dsps_fft2r_init_fc32 failed: %d", err);
    }

    // Symmetrical Hann window matching np.hanning(400)
    for (int i = 0; i < KWS_WIN_LENGTH; i++) {
        s_hann[i] = 0.5f * (1.0f - cosf(2.0f * (float)M_PI * i / (float)(KWS_WIN_LENGTH - 1)));
    }

    for (int c = 0; c < KWS_N_MFCC; c++) {
        float sd = KWS_TRAIN_STD[c];
        s_inv_std[c] = (sd > 1e-6f) ? (1.0f / sd) : 1.0f;
    }

    ESP_LOGI(TAG, "ESP-DSP MFCC initialized (%d frames x %d coeffs)", KWS_NUM_FRAMES, KWS_N_MFCC);
}

void mfcc_extract(const int16_t *pcm_19200, float *out_59x13) {
    // Causal 2nd-order 80 Hz Butterworth HPF (Direct Form II Transposed)
    // Computed incrementally into 400-sample sliding frame buffer to save 75.2KB RAM
    float z1 = 0.0f, z2 = 0.0f;
    const int overlap = KWS_WIN_LENGTH - KWS_HOP_SAMPLES;  // 80 samples

    const int num_bins = KWS_N_FFT / 2 + 1;
    const float inv_nfft = 1.0f / (float)KWS_N_FFT;
    float win_mean[KWS_N_MFCC] = {0};

    // Frame loop (59 frames)
    for (int t = 0; t < KWS_NUM_FRAMES; t++) {
        if (t == 0) {
            for (int i = 0; i < KWS_WIN_LENGTH; i++) {
                float x = (float)pcm_19200[i] / 32768.0f;
                float y = HPF_B0 * x + z1;
                z1 = HPF_B1 * x - HPF_A1 * y + z2;
                z2 = HPF_B2 * x - HPF_A2 * y;
                s_hpf_frame[i] = y;
            }
        } else {
            memmove(s_hpf_frame, s_hpf_frame + KWS_HOP_SAMPLES, overlap * sizeof(float));
            int base = t * KWS_HOP_SAMPLES + overlap;
            for (int i = 0; i < KWS_HOP_SAMPLES; i++) {
                float x = (float)pcm_19200[base + i] / 32768.0f;
                float y = HPF_B0 * x + z1;
                z1 = HPF_B1 * x - HPF_A1 * y + z2;
                z2 = HPF_B2 * x - HPF_A2 * y;
                s_hpf_frame[overlap + i] = y;
            }
        }

        // Apply Hann window + zero-pad into complex buffer
        memset(s_fft_buf, 0, sizeof(s_fft_buf));
        for (int i = 0; i < KWS_WIN_LENGTH; i++) {
            s_fft_buf[2 * i] = s_hpf_frame[i] * s_hann[i];
        }

        // ESP-DSP 512-point FFT + bit-reversal
        dsps_fft2r_fc32(s_fft_buf, KWS_N_FFT);
        dsps_bit_rev_fc32(s_fft_buf, KWS_N_FFT);

        // Power spectrum |X(k)|^2 / N_FFT
        for (int k = 0; k < num_bins; k++) {
            float re = s_fft_buf[2 * k];
            float im = s_fft_buf[2 * k + 1];
            s_power[k] = (re * re + im * im) * inv_nfft;
        }

        // 40 triangular Mel filters (20..7600 Hz) + natural log
        for (int m = 0; m < KWS_N_MELS; m++) {
            int fl = MEL_BIN_PTS[m];
            int fc = MEL_BIN_PTS[m + 1];
            int fr = MEL_BIN_PTS[m + 2];
            float e = 0.0f;
            if (fc > fl) {
                float inv_r = 1.0f / (float)(fc - fl);
                for (int k = fl; k <= fc && k < num_bins; k++) {
                    e += ((float)(k - fl) * inv_r) * s_power[k];
                }
            }
            if (fr > fc) {
                float inv_f = 1.0f / (float)(fr - fc);
                for (int k = fc; k <= fr && k < num_bins; k++) {
                    e += ((float)(fr - k) * inv_f) * s_power[k];
                }
            }
            s_log_mel[m] = logf(e + KWS_LOG_FLOOR);
        }

        // Orthonormal DCT-II -> 13 coefficients
        float *row = &out_59x13[t * KWS_N_MFCC];
        for (int c = 0; c < KWS_N_MFCC; c++) {
            float sum = 0.0f;
            for (int m = 0; m < KWS_N_MELS; m++) {
                sum += KWS_DCT_MATRIX[c][m] * s_log_mel[m];
            }
            row[c] = sum;
            win_mean[c] += sum;
        }
    }

    // 3. Per-window coefficient-wise mean subtraction + training mean/std norm
    const float inv_frames = 1.0f / (float)KWS_NUM_FRAMES;
    for (int c = 0; c < KWS_N_MFCC; c++) {
        win_mean[c] *= inv_frames;
    }
    for (int t = 0; t < KWS_NUM_FRAMES; t++) {
        float *row = &out_59x13[t * KWS_N_MFCC];
        for (int c = 0; c < KWS_N_MFCC; c++) {
            float centered = row[c] - win_mean[c];
            row[c] = (centered - KWS_TRAIN_MEAN[c]) * s_inv_std[c];
        }
    }
}

