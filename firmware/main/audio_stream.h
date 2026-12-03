#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    uint32_t packet_count;
    uint64_t pcm_samples_received;
    uint32_t sample_rate_hz;
    float rms;
    int16_t peak;
    int16_t min_val;
    int16_t max_val;
    uint32_t clipping_count;
    uint32_t ring_occupancy;
    uint32_t overflows;
    uint32_t underflows;
    uint32_t new_samples_since_last_infer;
    bool mic_validated;
    int64_t last_rx_us;
} audio_stats_t;

void audio_stream_init(void);
void audio_stream_reset(void);
void audio_stream_set_sample_rate(uint32_t sr_hz);

// Called from HFP incoming callback: copies PCM, resamples 8k->16k if CVSD, updates stats.
void audio_stream_push_pcm(const int16_t *pcm, size_t num_samples);

// Non-blocking copy of the newest 19,200 samples (1.2 s @ 16 kHz).
// Returns true if >= 19,200 samples have been collected AND >= min_new_samples arrived.
bool audio_stream_get_window(int16_t *out_19200, size_t min_new_samples);

void audio_stream_get_stats(audio_stats_t *out_stats);
bool audio_stream_is_mic_validated(void);

