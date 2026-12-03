#include "bluetooth_hfp.h"
#include "audio_stream.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "BT_HFP";
static const char *TARGET_NAME = "OnePlus Nord Buds 4 Pro";
static const char *NVS_NS = "bt_kws";
static const char *NVS_KEY_BDA = "peer_bda";
static const char *NVS_KEY_NAME = "peer_name";

#define MAX_CANDIDATES 12

typedef struct {
    esp_bd_addr_t bda;
    int8_t rssi;
    char name[64];
} bt_candidate_t;

static bt_hfp_state_t s_state = BT_STATE_INIT;
static hfp_codec_t s_codec = HFP_CODEC_NONE;
static esp_bd_addr_t s_peer_bda = {0};
static bool s_has_peer_bda = false;
static char s_peer_name[64] = "None";

static bt_candidate_t s_cands[MAX_CANDIDATES];
static int s_num_cands = 0;
static bool s_target_found = false;

static void save_bonded_peer(const esp_bd_addr_t bda, const char *name) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, NVS_KEY_BDA, bda, sizeof(esp_bd_addr_t));
        if (name && name[0]) nvs_set_str(h, NVS_KEY_NAME, name);
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "Saved bonded device to NVS");
    }
}

static bool load_bonded_peer(esp_bd_addr_t bda_out, char *name_out, size_t name_sz) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof(esp_bd_addr_t);
    esp_err_t err = nvs_get_blob(h, NVS_KEY_BDA, bda_out, &len);
    if (err == ESP_OK && len == sizeof(esp_bd_addr_t)) {
        size_t nlen = name_sz;
        if (nvs_get_str(h, NVS_KEY_NAME, name_out, &nlen) != ESP_OK) {
            snprintf(name_out, name_sz, "Bonded Earbuds");
        }
        nvs_close(h);
        return true;
    }
    nvs_close(h);
    return false;
}

static void hf_incoming_pcm_cb(const uint8_t *buf, uint32_t sz) {
    // Bluedroid internal codec delivers decoded 16-bit signed PCM here.
    // Copy immediately into static ring buffer; never allocate or block.
    if (buf && sz >= 2) {
        audio_stream_push_pcm((const int16_t *)buf, sz / sizeof(int16_t));
    }
}

static uint32_t hf_outgoing_pcm_cb(uint8_t *p_buf, uint32_t sz) {
    // Silence for AG->HF downlink
    if (p_buf && sz > 0) memset(p_buf, 0, sz);
    return sz;
}

static bool parse_eir_name(uint8_t *eir, char *out, size_t max_len) {
    if (!eir) return false;
    uint8_t len = 0;
    uint8_t *p = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &len);
    if (!p) p = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &len);
    if (p && len > 0) {
        size_t copy_len = (len < max_len - 1) ? len : (max_len - 1);
        memcpy(out, p, copy_len);
        out[copy_len] = '\0';
        return true;
    }
    return false;
}

static void add_or_update_candidate(const esp_bd_addr_t bda, int8_t rssi, const char *name) {
    for (int i = 0; i < s_num_cands; i++) {
        if (memcmp(s_cands[i].bda, bda, sizeof(esp_bd_addr_t)) == 0) {
            s_cands[i].rssi = rssi;
            if (name && name[0]) strncpy(s_cands[i].name, name, sizeof(s_cands[i].name) - 1);
            return;
        }
    }
    if (s_num_cands < MAX_CANDIDATES) {
        memcpy(s_cands[s_num_cands].bda, bda, sizeof(esp_bd_addr_t));
        s_cands[s_num_cands].rssi = rssi;
        snprintf(s_cands[s_num_cands].name, sizeof(s_cands[s_num_cands].name), "%s", (name && name[0]) ? name : "<unknown>");
        s_num_cands++;
    }
}

static void connect_to_peer(const esp_bd_addr_t bda, const char *name) {
    memcpy(s_peer_bda, bda, sizeof(esp_bd_addr_t));
    s_has_peer_bda = true;
    snprintf(s_peer_name, sizeof(s_peer_name), "%s", (name && name[0]) ? name : TARGET_NAME);
    s_state = BT_STATE_HFP_SLC_CONNECTING;
    ESP_LOGI(TAG, "Connecting HFP SLC to %s [%02x:%02x:%02x:%02x:%02x:%02x]...",
             s_peer_name, bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    esp_hf_ag_slc_connect(s_peer_bda);
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
    switch (event) {
        case ESP_BT_GAP_DISC_RES_EVT: {
            char dev_name[64] = {0};
            int8_t rssi = -127;
            for (int i = 0; i < param->disc_res.num_prop; i++) {
                esp_bt_gap_dev_prop_t *p = &param->disc_res.prop[i];
                if (p->type == ESP_BT_GAP_DEV_PROP_BDNAME && p->val && p->len > 0) {
                    size_t cl = (p->len < sizeof(dev_name) - 1) ? p->len : (sizeof(dev_name) - 1);
                    memcpy(dev_name, p->val, cl);
                    dev_name[cl] = '\0';
                } else if (p->type == ESP_BT_GAP_DEV_PROP_EIR && p->val) {
                    if (!dev_name[0]) parse_eir_name((uint8_t *)p->val, dev_name, sizeof(dev_name));
                } else if (p->type == ESP_BT_GAP_DEV_PROP_RSSI && p->val) {
                    rssi = *(int8_t *)p->val;
                }
            }
            add_or_update_candidate(param->disc_res.bda, rssi, dev_name);
            if (dev_name[0]) {
                ESP_LOGI(TAG, "Discovered [%02x:%02x:%02x:%02x:%02x:%02x] RSSI=%d Name='%s'",
                         param->disc_res.bda[0], param->disc_res.bda[1], param->disc_res.bda[2],
                         param->disc_res.bda[3], param->disc_res.bda[4], param->disc_res.bda[5],
                         rssi, dev_name);
            }
            if (!s_target_found && strstr(dev_name, TARGET_NAME) != NULL) {
                s_target_found = true;
                s_state = BT_STATE_DEVICE_DISCOVERED;
                ESP_LOGI(TAG, "Target earbuds found: %s! Stopping discovery and connecting...", dev_name);
                esp_bt_gap_cancel_discovery();
                connect_to_peer(param->disc_res.bda, dev_name);
            }
            break;
        }
        case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
            if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED && !s_target_found) {
                ESP_LOGW(TAG, "Discovery finished without exact match '%s'. Found %d device(s).", TARGET_NAME, s_num_cands);
                bluetooth_hfp_print_candidates();
                s_state = BT_STATE_WAITING_FOR_USER_PAIRING;
            }
            break;
        case ESP_BT_GAP_AUTH_CMPL_EVT:
            if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
                ESP_LOGI(TAG, "Bonding/Auth success with %s", param->auth_cmpl.device_name);
                save_bonded_peer(param->auth_cmpl.bda, (const char *)param->auth_cmpl.device_name);
            } else {
                ESP_LOGE(TAG, "Auth failed: status=%d", param->auth_cmpl.stat);
                s_state = BT_STATE_RECONNECTION_REQUIRED;
            }
            break;
        case ESP_BT_GAP_PIN_REQ_EVT: {
            esp_bt_pin_code_t pin = {'0', '0', '0', '0'};
            esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
            break;
        }
        case ESP_BT_GAP_CFM_REQ_EVT:
            esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
            break;
        default:
            break;
    }
}

static esp_timer_handle_t s_sco_timer = nullptr;

static void sco_connect_timer_cb(void *arg) {
    if (s_has_peer_bda && s_state == BT_STATE_HFP_AUDIO_CONNECTING) {
        ESP_LOGI(TAG, "Opening HFP eSCO audio channel...");
        esp_err_t err = esp_hf_ag_audio_connect(s_peer_bda);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_hf_ag_audio_connect returned 0x%x", err);
        }
    }
}

static void hf_ag_cb(esp_hf_cb_event_t event, esp_hf_cb_param_t *param) {
    switch (event) {
        case ESP_HF_CONNECTION_STATE_EVT:
            ESP_LOGI(TAG, "HFP SLC state=%d", param->conn_stat.state);
            if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
                memcpy(s_peer_bda, param->conn_stat.remote_bda, sizeof(esp_bd_addr_t));
                s_has_peer_bda = true;
                ESP_LOGI(TAG, "HFP service level connected!");
                save_bonded_peer(s_peer_bda, s_peer_name);
                s_state = BT_STATE_HFP_AUDIO_CONNECTING;
                if (s_sco_timer) {
                    esp_timer_stop(s_sco_timer);
                    esp_timer_start_once(s_sco_timer, 600000); // 600 ms delay for WBS negotiation
                }
            } else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTED) {
                if (s_sco_timer) esp_timer_stop(s_sco_timer);
                ESP_LOGW(TAG, "HFP device disconnected! Device states preserved; no INMP441 fallback.");
                s_codec = HFP_CODEC_NONE;
                s_state = BT_STATE_RECONNECTION_REQUIRED;
            }
            break;

        case ESP_HF_AUDIO_STATE_EVT:
            if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED) {
                s_codec = HFP_CODEC_CVSD_8K;
                audio_stream_set_sample_rate(8000);
                audio_stream_reset();
                s_state = BT_STATE_AUDIO_STREAM_VALIDATION;
                ESP_LOGI(TAG, "HFP audio connected | Codec: CVSD | Input sample rate: 8000 Hz (resampling -> 16000 Hz)");
            } else if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC) {
                s_codec = HFP_CODEC_MSBC_16K;
                audio_stream_set_sample_rate(16000);
                audio_stream_reset();
                s_state = BT_STATE_AUDIO_STREAM_VALIDATION;
                ESP_LOGI(TAG, "HFP audio connected | Codec: mSBC | Input sample rate: 16000 Hz");
            } else if (param->audio_stat.state == ESP_HF_AUDIO_STATE_DISCONNECTED) {
                ESP_LOGW(TAG, "HFP audio disconnected!");
                s_codec = HFP_CODEC_NONE;
                if (s_state == BT_STATE_READY_FOR_KWS || s_state == BT_STATE_AUDIO_STREAM_VALIDATION) {
                    s_state = BT_STATE_RECONNECTION_REQUIRED;
                }
            }
            break;

        case ESP_HF_WBS_RESPONSE_EVT:
            ESP_LOGI(TAG, "HFP WBS capability event: %d", param->wbs_rep.codec);
            break;

        case ESP_HF_CIND_RESPONSE_EVT:
            ESP_LOGI(TAG, "HFP CIND request -> sending indicator status");
            esp_hf_ag_cind_response(param->cind_rep.remote_addr,
                                    ESP_HF_CALL_STATUS_NO_CALLS,
                                    ESP_HF_CALL_SETUP_STATUS_IDLE,
                                    ESP_HF_NETWORK_STATE_AVAILABLE,
                                    4,
                                    ESP_HF_ROAMING_STATUS_INACTIVE,
                                    5,
                                    ESP_HF_CALL_HELD_STATUS_NONE);
            break;

        case ESP_HF_COPS_RESPONSE_EVT:
            esp_hf_ag_cops_response(param->cops_rep.remote_addr, (char *)"ESP32-AG");
            break;

        case ESP_HF_CLCC_RESPONSE_EVT:
            esp_hf_ag_clcc_response(param->clcc_rep.remote_addr, 0,
                                    ESP_HF_CURRENT_CALL_DIRECTION_OUTGOING,
                                    ESP_HF_CURRENT_CALL_STATUS_ACTIVE,
                                    ESP_HF_CURRENT_CALL_MODE_VOICE,
                                    ESP_HF_CURRENT_CALL_MPTY_TYPE_SINGLE,
                                    (char *)"", ESP_HF_CALL_ADDR_TYPE_UNKNOWN);
            break;

        case ESP_HF_CNUM_RESPONSE_EVT:
            esp_hf_ag_cnum_response(param->cnum_rep.remote_addr, (char *)"123456", 129,
                                    ESP_HF_SUBSCRIBER_SERVICE_TYPE_VOICE);
            break;

        case ESP_HF_UNAT_RESPONSE_EVT:
            ESP_LOGI(TAG, "HFP unknown AT cmd: %s", param->unat_rep.unat ? param->unat_rep.unat : "");
            esp_hf_ag_unknown_at_send(param->unat_rep.remote_addr, NULL);
            break;

        case ESP_HF_IND_UPDATE_EVT:
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_CALL, ESP_HF_CALL_STATUS_NO_CALLS);
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_CALLSETUP, ESP_HF_CALL_SETUP_STATUS_IDLE);
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_SERVICE, ESP_HF_NETWORK_STATE_AVAILABLE);
            break;

        default:
            ESP_LOGI(TAG, "HFP event=%d", (int)event);
            break;
    }
}

void bluetooth_hfp_init(void) {
    s_state = BT_STATE_INIT;
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_BLE));

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());

    esp_bt_gap_set_device_name("ESP32_SMART_HOME_AG");
    esp_bt_gap_register_callback(gap_cb);
    esp_hf_ag_register_callback(hf_ag_cb);
    esp_hf_ag_register_data_callback(hf_incoming_pcm_cb, hf_outgoing_pcm_cb);
    esp_hf_ag_init();

    esp_timer_create_args_t t_args = {};
    t_args.callback = &sco_connect_timer_cb;
    t_args.name = "sco_conn";
    esp_timer_create(&t_args, &s_sco_timer);

    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof(uint8_t));
    esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);

    if (load_bonded_peer(s_peer_bda, s_peer_name, sizeof(s_peer_name))) {
        s_has_peer_bda = true;
        ESP_LOGI(TAG, "Found bonded earbuds in NVS: %s. Attempting auto-reconnect...", s_peer_name);
        connect_to_peer(s_peer_bda, s_peer_name);
    } else {
        s_state = BT_STATE_WAITING_FOR_USER_PAIRING;
    }
}

void bluetooth_hfp_start_pair(void) {
    s_num_cands = 0;
    s_target_found = false;
    s_state = BT_STATE_SCANNING;
    ESP_LOGI(TAG, "Starting Classic BT discovery for '%s' (10s)...", TARGET_NAME);
    esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0);
}

void bluetooth_hfp_reconnect(void) {
    if (s_has_peer_bda) {
        connect_to_peer(s_peer_bda, s_peer_name);
    } else {
        ESP_LOGW(TAG, "No bonded earbuds stored in NVS. Put buds in pairing mode and type PAIR.");
        s_state = BT_STATE_WAITING_FOR_USER_PAIRING;
    }
}

void bluetooth_hfp_select_candidate(int idx) {
    if (idx < 0 || idx >= s_num_cands) {
        ESP_LOGW(TAG, "Invalid candidate index %d", idx);
        return;
    }
    esp_bt_gap_cancel_discovery();
    connect_to_peer(s_cands[idx].bda, s_cands[idx].name);
}

void bluetooth_hfp_print_candidates(void) {
    printf("\nDiscovered Bluetooth devices (%d):\n", s_num_cands);
    for (int i = 0; i < s_num_cands; i++) {
        printf("  [%d] %02x:%02x:%02x:%02x:%02x:%02x | RSSI=%d | %s\n",
               i, s_cands[i].bda[0], s_cands[i].bda[1], s_cands[i].bda[2],
               s_cands[i].bda[3], s_cands[i].bda[4], s_cands[i].bda[5],
               s_cands[i].rssi, s_cands[i].name);
    }
    if (s_num_cands > 0) {
        printf("Type 'SELECT <index>' to connect to a listed device, or 'PAIR' to scan again.\n");
    }
}

void bluetooth_hfp_mark_mic_validated(void) {
    if (s_state == BT_STATE_AUDIO_STREAM_VALIDATION) {
        s_state = BT_STATE_READY_FOR_KWS;
    }
}

bt_hfp_state_t bluetooth_hfp_get_state(void) { return s_state; }
hfp_codec_t bluetooth_hfp_get_codec(void) { return s_codec; }
const char *bluetooth_hfp_peer_name(void) { return s_peer_name; }
bool bluetooth_hfp_is_audio_connected(void) {
    return (s_state == BT_STATE_AUDIO_STREAM_VALIDATION || s_state == BT_STATE_READY_FOR_KWS);
}

const char *bluetooth_hfp_codec_str(void) {
    switch (s_codec) {
        case HFP_CODEC_CVSD_8K: return "CVSD (8 kHz -> 16 kHz)";
        case HFP_CODEC_MSBC_16K: return "mSBC (16 kHz)";
        default: return "NONE";
    }
}

const char *bluetooth_hfp_state_str(bt_hfp_state_t st) {
    switch (st) {
        case BT_STATE_INIT: return "BLUETOOTH_INITIALIZATION";
        case BT_STATE_WAITING_FOR_USER_PAIRING: return "WAITING_FOR_USER_PAIRING";
        case BT_STATE_SCANNING: return "BLUETOOTH_SCANNING";
        case BT_STATE_DEVICE_DISCOVERED: return "DEVICE_DISCOVERED";
        case BT_STATE_PAIRING_OR_BONDING: return "PAIRING_OR_BONDING";
        case BT_STATE_HFP_SLC_CONNECTING: return "HFP_SERVICE_LEVEL_CONNECTING";
        case BT_STATE_HFP_AUDIO_CONNECTING: return "HFP_AUDIO_CONNECTING";
        case BT_STATE_AUDIO_STREAM_VALIDATION: return "AUDIO_STREAM_VALIDATION";
        case BT_STATE_READY_FOR_KWS: return "READY_FOR_KEYWORD_SPOTTING";
        case BT_STATE_RECONNECTION_REQUIRED: return "RECONNECTION_REQUIRED";
        default: return "UNKNOWN";
    }
}

const char *bluetooth_hfp_oled_line(void) {
    switch (s_state) {
        case BT_STATE_WAITING_FOR_USER_PAIRING: return "WAITING FOR BUDS";
        case BT_STATE_SCANNING: return "SCANNING...";
        case BT_STATE_DEVICE_DISCOVERED: return "DEVICE FOUND";
        case BT_STATE_HFP_SLC_CONNECTING:
        case BT_STATE_HFP_AUDIO_CONNECTING: return "CONNECTING HFP";
        case BT_STATE_AUDIO_STREAM_VALIDATION: return "CHECKING MIC";
        case BT_STATE_READY_FOR_KWS: return "BUDS CONNECTED";
        case BT_STATE_RECONNECTION_REQUIRED: return "PAIRING MODE";
        default: return "BT: CONNECTING";
    }
}

