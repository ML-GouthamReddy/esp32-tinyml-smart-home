#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    BT_STATE_INIT = 0,
    BT_STATE_WAITING_FOR_USER_PAIRING,
    BT_STATE_SCANNING,
    BT_STATE_DEVICE_DISCOVERED,
    BT_STATE_PAIRING_OR_BONDING,
    BT_STATE_HFP_SLC_CONNECTING,
    BT_STATE_HFP_AUDIO_CONNECTING,
    BT_STATE_AUDIO_STREAM_VALIDATION,
    BT_STATE_READY_FOR_KWS,
    BT_STATE_RECONNECTION_REQUIRED
} bt_hfp_state_t;

typedef enum {
    HFP_CODEC_NONE = 0,
    HFP_CODEC_CVSD_8K,
    HFP_CODEC_MSBC_16K
} hfp_codec_t;

void bluetooth_hfp_init(void);
void bluetooth_hfp_start_pair(void);
void bluetooth_hfp_reconnect(void);
void bluetooth_hfp_select_candidate(int idx);
void bluetooth_hfp_print_candidates(void);
void bluetooth_hfp_mark_mic_validated(void);

bt_hfp_state_t bluetooth_hfp_get_state(void);
const char *bluetooth_hfp_state_str(bt_hfp_state_t st);
const char *bluetooth_hfp_oled_line(void);
hfp_codec_t bluetooth_hfp_get_codec(void);
const char *bluetooth_hfp_codec_str(void);
const char *bluetooth_hfp_peer_name(void);
bool bluetooth_hfp_is_audio_connected(void);

