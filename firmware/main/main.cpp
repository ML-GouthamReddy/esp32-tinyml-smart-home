#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/uart.h"

#include "dsp_config.h"
#include "model_data.h"
#include "device_control.h"
#include "oled_display.h"
#include "audio_stream.h"
#include "bluetooth_hfp.h"
#include "mfcc.h"
#include "inference.h"

static const char *TAG = "MAIN";
static const char *CLASS_NAMES[KWS_NUM_CLASSES] = {
    "light_on", "light_off", "fan_on", "fan_off", "background"
};

// 1.2s working window allocated once on heap (38.4KB) + static MFCC buffer
static int16_t *s_pcm_window = nullptr;
static float s_mfcc_features[KWS_NUM_FRAMES * KWS_N_MFCC];

static int64_t s_last_mfcc_us = 0;
static int64_t s_last_quant_us = 0;
static int64_t s_last_invoke_us = 0;
static int64_t s_last_total_us = 0;

static void print_pairing_instructions(void) {
    printf("\n============================================================\n");
    printf("OnePlus Nord Buds 4 Pro microphone setup.\n\n");
    printf("Please perform these steps:\n");
    printf("1. Put both earbuds inside their charging case.\n");
    printf("2. Keep the case lid OPEN.\n");
    printf("3. Press and hold the case function button for ~2 seconds.\n");
    printf("4. Wait for the white status indicator to flash.\n");
    printf("5. Temporarily turn off Bluetooth on your phone or other previously paired device.\n");
    printf("6. Keep the earbuds in pairing mode.\n\n");
    printf("When ready, type: PAIR\n");
    printf("============================================================\n\n");
}

static void print_help(void) {
    printf("\nSupported Serial Commands (115200 baud):\n");
    printf("  HELP            - Show this help\n");
    printf("  PAIR            - Start Bluetooth scan & pair OnePlus Nord Buds 4 Pro\n");
    printf("  RECONNECT       - Reconnect to bonded earbuds in NVS\n");
    printf("  SELECT <idx>    - Connect to discovered candidate by index\n");
    printf("  RETRY           - Reset audio stats & retry validation/connection\n");
    printf("  STATUS          - Show BT, device, and memory status\n");
    printf("  MIC_TEST        - Print live microphone PCM & RMS diagnostics\n");
    printf("  AUDIO_STATS     - Print HFP packet, codec, and ring buffer stats\n");
    printf("  INFERENCE_STATS - Print MFCC, quantization, and TFLM timings\n");
    printf("  REC <label>     - Capture 1.2s PCM over serial (for calibration)\n\n");
}

static void print_audio_stats(void) {
    audio_stats_t st;
    audio_stream_get_stats(&st);
    printf("\n--- AUDIO / MIC DIAGNOSTICS ---\n");
    printf("HFP packet count:       %lu\n", (unsigned long)st.packet_count);
    printf("PCM samples received:   %llu\n", (unsigned long long)st.pcm_samples_received);
    printf("Negotiated codec:       %s\n", bluetooth_hfp_codec_str());
    printf("Input sample rate:      %lu Hz\n", (unsigned long)st.sample_rate_hz);
    printf("RMS:                    %.6f\n", st.rms);
    printf("Peak:                   %d\n", st.peak);
    printf("Minimum:                %d\n", st.min_val);
    printf("Maximum:                %d\n", st.max_val);
    printf("Clipping count:         %lu\n", (unsigned long)st.clipping_count);
    printf("Ring buffer occupancy:  %lu / %d samples\n", (unsigned long)st.ring_occupancy, KWS_WINDOW_SAMPLES);
    printf("Audio overflows:        %lu\n", (unsigned long)st.overflows);
    printf("Audio underflows:       %lu\n", (unsigned long)st.underflows);
    printf("Mic validated:          %s\n", st.mic_validated ? "YES" : "NO");
    printf("-------------------------------\n");
}

static void print_status(void) {
    printf("\n--- SYSTEM STATUS ---\n");
    printf("BT State:        %s\n", bluetooth_hfp_state_str(bluetooth_hfp_get_state()));
    printf("Peer Device:     %s\n", bluetooth_hfp_peer_name());
    printf("Codec:           %s\n", bluetooth_hfp_codec_str());
    printf("Light (GPIO 4):  %s\n", device_control_is_light_on() ? "ON" : "OFF");
    printf("Fan (GPIO 18):   %s\n", device_control_is_fan_on() ? "ON" : "OFF");
    printf("Free heap:       %lu bytes\n", (unsigned long)esp_get_free_heap_size());
    printf("Min free heap:   %lu bytes\n", (unsigned long)esp_get_minimum_free_heap_size());
    printf("Largest block:   %lu bytes\n", (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    printf("Tensor arena:    %zu / %zu bytes\n", inference_get_arena_used(), inference_get_arena_total());
    printf("Model flash:     %u bytes\n", g_kws_model_data_len);
    printf("---------------------\n");
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static void handle_serial_cmd(const char *cmd) {
    if (strcmp(cmd, "HELP") == 0) {
        print_help();
    } else if (strcmp(cmd, "PAIR") == 0) {
        bluetooth_hfp_start_pair();
    } else if (strcmp(cmd, "RECONNECT") == 0) {
        bluetooth_hfp_reconnect();
    } else if (strncmp(cmd, "SELECT ", 7) == 0) {
        bluetooth_hfp_select_candidate(atoi(cmd + 7));
    } else if (strcmp(cmd, "RETRY") == 0) {
        audio_stream_reset();
        bluetooth_hfp_reconnect();
    } else if (strcmp(cmd, "STATUS") == 0) {
        print_status();
    } else if (strcmp(cmd, "MIC_TEST") == 0 || strcmp(cmd, "AUDIO_STATS") == 0) {
        print_audio_stats();
    } else if (strcmp(cmd, "INFERENCE_STATS") == 0) {
        printf("\n--- INFERENCE TIMINGS ---\n");
        printf("MFCC computation:  %.2f ms\n", s_last_mfcc_us / 1000.0);
        printf("INT8 quantization: %.2f ms\n", s_last_quant_us / 1000.0);
        printf("TFLM Invoke:       %.2f ms\n", s_last_invoke_us / 1000.0);
        printf("Total KWS latency: %.2f ms\n", s_last_total_us / 1000.0);
        printf("-------------------------\n");
    } else if (strncmp(cmd, "REC ", 4) == 0) {
        if (audio_stream_get_window(s_pcm_window, 0)) {
            uint32_t crc = crc32_ieee((const uint8_t *)s_pcm_window, sizeof(s_pcm_window));
            printf("WAVSTART %d %08lX\n", KWS_WINDOW_SAMPLES, (unsigned long)crc);
            fflush(stdout);
            fwrite(s_pcm_window, sizeof(int16_t), KWS_WINDOW_SAMPLES, stdout);
            fflush(stdout);
        } else {
            printf("ERR: Audio window not ready\n");
        }
    } else if (cmd[0] != '\0') {
        printf("Unknown command '%s'. Type HELP.\n", cmd);
    }
}

static void serial_cli_task(void *arg) {
    char line[64];
    int pos = 0;
    uint8_t ch;
    while (1) {
        int r = uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(50));
        if (r > 0) {
            if (ch == '\r' || ch == '\n') {
                if (pos > 0) {
                    line[pos] = '\0';
                    handle_serial_cmd(line);
                    pos = 0;
                }
            } else if (pos < (int)sizeof(line) - 1) {
                line[pos++] = (char)ch;
            }
        }
    }
}

static void kws_task(void *arg) {
    bool ready_announced = false;
    int last_cmd = CMD_NONE;
    int64_t last_cmd_us = 0;
    bool cooldown_locked = false;
    int64_t last_diag_us = 0;
    const char *last_cmd_msg = "LISTENING...";

    while (1) {
        bt_hfp_state_t st = bluetooth_hfp_get_state();

        if (st == BT_STATE_AUDIO_STREAM_VALIDATION) {
            ready_announced = false;
            int64_t now = esp_timer_get_time();
            if (audio_stream_is_mic_validated()) {
                bluetooth_hfp_mark_mic_validated();
                oled_display_status("MIC AUDIO ACTIVE", bluetooth_hfp_oled_line(),
                                    device_control_is_light_on(), device_control_is_fan_on());
                printf("\nBLUETOOTH MICROPHONE READY\n");
                printf("TINYML KEYWORD SPOTTING ACTIVE\n\n");
                ready_announced = true;
            } else if (now - last_diag_us > 2000000) {
                last_diag_us = now;
                print_audio_stats();
                audio_stats_t ast;
                audio_stream_get_stats(&ast);
                oled_display_status((ast.packet_count == 0) ? "MIC AUDIO MISSING" : "CHECKING MIC",
                                    bluetooth_hfp_oled_line(),
                                    device_control_is_light_on(), device_control_is_fan_on());
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (st != BT_STATE_READY_FOR_KWS) {
            ready_announced = false;
            oled_display_status(last_cmd_msg, bluetooth_hfp_oled_line(),
                                device_control_is_light_on(), device_control_is_fan_on());
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        if (!ready_announced) {
            ready_announced = true;
            printf("BLUETOOTH MICROPHONE READY\nTINYML KEYWORD SPOTTING ACTIVE\n");
        }

        // Run inference every 200 ms (3200 new samples @ 16 kHz)
        if (audio_stream_get_window(s_pcm_window, KWS_HOP_SAMPLES * 10)) {
            int64_t t_total0 = esp_timer_get_time();

            // Check minimum audio volume
            int64_t sum_sq = 0;
            for (int i = 0; i < KWS_WINDOW_SAMPLES; i++) {
                int32_t v = s_pcm_window[i];
                sum_sq += (int64_t)v * (int64_t)v;
            }
            float win_rms = sqrtf((float)sum_sq / (float)KWS_WINDOW_SAMPLES) / 32768.0f;
            if (win_rms < KWS_MIN_VOLUME) {
                inference_reset_history();
                if (cooldown_locked) {
                    cooldown_locked = false;
                    last_cmd = CMD_NONE;
                }
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }

            int64_t tm0 = esp_timer_get_time();
            mfcc_extract(s_pcm_window, s_mfcc_features);
            int64_t tm1 = esp_timer_get_time();

            kws_inference_result_t res = inference_run(s_mfcc_features);
            int64_t t_total1 = esp_timer_get_time();

            s_last_mfcc_us = tm1 - tm0;
            s_last_quant_us = res.quantize_us;
            s_last_invoke_us = res.invoke_us;
            s_last_total_us = t_total1 - t_total0;

            int64_t now = esp_timer_get_time();
            if (res.accepted) {
                bool allow = true;
                if (cooldown_locked && res.predicted_class == last_cmd) {
                    if ((now - last_cmd_us) < (int64_t)(KWS_COOLDOWN_SECONDS * 1000000.0f)) {
                        allow = false;
                    }
                }
                if (allow) {
                    device_action_t act = device_control_execute((kws_command_t)res.predicted_class);
                    last_cmd_msg = act.oled_msg;
                    oled_display_status(act.oled_msg, bluetooth_hfp_oled_line(), act.light_on, act.fan_on);
                    printf("[KWS] %s (conf=%.3f, margin=%.3f) -> %s | MFCC=%.1fms Invoke=%.1fms\n",
                           CLASS_NAMES[res.predicted_class], res.confidence, res.margin, act.oled_msg,
                           s_last_mfcc_us / 1000.0, s_last_invoke_us / 1000.0);
                    last_cmd = res.predicted_class;
                    last_cmd_us = now;
                    cooldown_locked = true;
                }
            } else if (res.predicted_class == 4) {
                if (cooldown_locked) {
                    cooldown_locked = false;
                    last_cmd = CMD_NONE;
                }
            } else if (res.confidence >= 0.45f) {
                printf("[KWS_CAND] %s (conf=%.3f, margin=%.3f, rms=%.4f)\n",
                       CLASS_NAMES[res.predicted_class], res.confidence, res.margin, win_rms);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

extern "C" void app_main(void) {
    printf("\n============================================================\n");
    printf("Bluetooth microphone mode enabled\n");
    printf("INMP441 audio input disabled\n");
    printf("============================================================\n\n");

    // 1. Start both LED and Fan ON immediately
    device_control_init();

    // 2. Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    // 3. Initialize OLED & show initial ON state
    oled_display_init();
    oled_display_status("BT: CONNECTING", "WAITING FOR BUDS",
                        device_control_is_light_on(), device_control_is_fan_on());

    // 4. Initialize UART0 for interactive CLI
    uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0);

    // 5. Allocate reusable 1.2s window once and initialize Audio Ring Buffer, ESP-DSP MFCC, and TFLM
    s_pcm_window = (int16_t *)heap_caps_malloc(KWS_WINDOW_SAMPLES * sizeof(int16_t), MALLOC_CAP_8BIT);
    if (!s_pcm_window) {
        ESP_LOGE(TAG, "Failed to allocate 1.2s PCM window!");
    }
    audio_stream_init();
    mfcc_init();
    if (!inference_init()) {
        ESP_LOGE(TAG, "TFLite Micro init failed!");
        oled_display_status("MODEL ERROR", "INIT FAILED",
                            device_control_is_light_on(), device_control_is_fan_on());
    }

    // 6. Initialize Bluetooth Classic HFP AG
    bluetooth_hfp_init();
    print_pairing_instructions();
    print_help();
    print_status();

    xTaskCreatePinnedToCore(serial_cli_task, "serial_cli", 4096, NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(kws_task, "kws_task", 8192, NULL, 5, NULL, 1);
}

