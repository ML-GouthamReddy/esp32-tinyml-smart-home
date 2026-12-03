#include "audio_stream.h"
#include "dsp_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

#define RING_CAPACITY 20000  // > 19,200 (1.2s @ 16kHz)

static int16_t *s_ring = nullptr;
static size_t s_write_idx = 0;
static size_t s_total_written = 0;
static uint32_t s_input_sr = 16000;
static int16_t s_prev_8k = 0;

static audio_stats_t s_stats;
static uint32_t s_speech_frames_seen = 0;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

void audio_stream_init(void) {
    if (!s_ring) {
        s_ring = (int16_t *)heap_caps_malloc(RING_CAPACITY * sizeof(int16_t), MALLOC_CAP_8BIT);
    }
    audio_stream_reset();
}

void audio_stream_reset(void) {
    portENTER_CRITICAL(&s_mux);
    if (s_ring) memset(s_ring, 0, RING_CAPACITY * sizeof(int16_t));
    s_write_idx = 0;
    s_total_written = 0;
    s_prev_8k = 0;
    s_speech_frames_seen = 0;
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.sample_rate_hz = s_input_sr;
    s_stats.min_val = 32767;
    s_stats.max_val = -32768;
    portEXIT_CRITICAL(&s_mux);
}

void audio_stream_set_sample_rate(uint32_t sr_hz) {
    portENTER_CRITICAL(&s_mux);
    s_input_sr = (sr_hz == 8000) ? 8000 : 16000;
    s_stats.sample_rate_hz = s_input_sr;
    portEXIT_CRITICAL(&s_mux);
}

static inline void push_16k_sample(int16_t sample, int64_t *sum_sq, int16_t *pk, int16_t *mn, int16_t *mx, uint32_t *clips) {
    s_ring[s_write_idx] = sample;
    s_write_idx = (s_write_idx + 1) % RING_CAPACITY;
    s_total_written++;

    int32_t v = (int32_t)sample;
    *sum_sq += (int64_t)v * (int64_t)v;
    int16_t av = (sample == -32768) ? 32767 : (int16_t)abs(v);
    if (av > *pk) *pk = av;
    if (sample < *mn) *mn = sample;
    if (sample > *mx) *mx = sample;
    if (sample >= 32760 || sample <= -32760) (*clips)++;
}

void audio_stream_push_pcm(const int16_t *pcm, size_t num_samples) {
    if (!pcm || num_samples == 0 || !s_ring) return;

    int64_t sum_sq = 0;
    int16_t pk = 0, mn = 32767, mx = -32768;
    uint32_t clips = 0;
    size_t pushed = 0;

    portENTER_CRITICAL(&s_mux);
    uint32_t sr = s_input_sr;
    for (size_t i = 0; i < num_samples; i++) {
        int16_t cur = pcm[i];
        if (sr == 8000) {
            // 2x linear interpolation 8 kHz -> 16 kHz
            int16_t mid = (int16_t)(((int32_t)s_prev_8k + (int32_t)cur) >> 1);
            push_16k_sample(mid, &sum_sq, &pk, &mn, &mx, &clips);
            push_16k_sample(cur, &sum_sq, &pk, &mn, &mx, &clips);
            s_prev_8k = cur;
            pushed += 2;
        } else {
            push_16k_sample(cur, &sum_sq, &pk, &mn, &mx, &clips);
            pushed += 1;
        }
    }

    float pkt_rms = sqrtf((float)sum_sq / (float)(pushed > 0 ? pushed : 1)) / 32768.0f;
    s_stats.packet_count++;
    s_stats.pcm_samples_received += num_samples;
    s_stats.rms = 0.7f * s_stats.rms + 0.3f * pkt_rms;
    s_stats.peak = pk;
    s_stats.min_val = mn;
    s_stats.max_val = mx;
    s_stats.clipping_count += clips;
    s_stats.new_samples_since_last_infer += (uint32_t)pushed;
    if (s_stats.new_samples_since_last_infer > RING_CAPACITY) {
        s_stats.overflows++;
    }
    s_stats.ring_occupancy = (s_total_written < KWS_WINDOW_SAMPLES) ? (uint32_t)s_total_written : KWS_WINDOW_SAMPLES;
    s_stats.last_rx_us = esp_timer_get_time();

    // Validate microphone only after non-zero audio + speech-level RMS is observed
    if (pk > 50 && s_stats.rms > 0.0005f) {
        s_speech_frames_seen++;
        if (s_speech_frames_seen >= 5) {
            s_stats.mic_validated = true;
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

bool audio_stream_get_window(int16_t *out_19200, size_t min_new_samples) {
    if (!out_19200 || !s_ring) return false;

    portENTER_CRITICAL(&s_mux);
    if (s_total_written < KWS_WINDOW_SAMPLES) {
        s_stats.underflows++;
        portEXIT_CRITICAL(&s_mux);
        return false;
    }
    if (s_stats.new_samples_since_last_infer < min_new_samples) {
        portEXIT_CRITICAL(&s_mux);
        return false;
    }

    size_t start = (s_write_idx + RING_CAPACITY - KWS_WINDOW_SAMPLES) % RING_CAPACITY;
    if (start + KWS_WINDOW_SAMPLES <= RING_CAPACITY) {
        memcpy(out_19200, &s_ring[start], KWS_WINDOW_SAMPLES * sizeof(int16_t));
    } else {
        size_t first = RING_CAPACITY - start;
        memcpy(out_19200, &s_ring[start], first * sizeof(int16_t));
        memcpy(out_19200 + first, s_ring, (KWS_WINDOW_SAMPLES - first) * sizeof(int16_t));
    }
    s_stats.new_samples_since_last_infer = 0;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

void audio_stream_get_stats(audio_stats_t *out_stats) {
    if (!out_stats) return;
    portENTER_CRITICAL(&s_mux);
    *out_stats = s_stats;
    portEXIT_CRITICAL(&s_mux);
}

bool audio_stream_is_mic_validated(void) {
    bool v;
    portENTER_CRITICAL(&s_mux);
    v = s_stats.mic_validated;
    portEXIT_CRITICAL(&s_mux);
    return v;
}

