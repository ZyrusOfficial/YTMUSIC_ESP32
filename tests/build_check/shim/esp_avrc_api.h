#pragma once
#include "esp_err.h"

typedef enum { ESP_AVRC_CT_CONNECTION_STATE_EVT = 0, ESP_AVRC_CT_PASSTHROUGH_RSP_EVT, ESP_AVRC_CT_MAX } esp_avrc_ct_cb_event_t;
typedef union { int _dummy; } esp_avrc_ct_cb_param_t;
typedef enum { ESP_AVRC_PT_CMD_PLAY = 0x44, ESP_AVRC_PT_CMD_PAUSE = 0x46 } esp_avrc_pt_cmd_t;
typedef enum { ESP_AVRC_TG_CONNECTION_STATE_EVT = 0, ESP_AVRC_TG_MAX } esp_avrc_tg_cb_event_t;
typedef union { int _dummy2; } esp_avrc_tg_cb_param_t;
typedef enum { ESP_AVRC_PLAYBACK_STOPPED = 0, ESP_AVRC_PLAYBACK_PLAYING, ESP_AVRC_PLAYBACK_PAUSED } esp_avrc_playback_stat_t;
typedef enum { ESP_AVRC_RN_PLAY_STATUS_CHANGE = 0, ESP_AVRC_RN_TRACK_CHANGE = 2, ESP_AVRC_RN_VOLUME_CHANGE = 13, ESP_AVRC_RN_MAX = 14 } esp_avrc_rn_event_ids_t;

#include "esp_err.h"
esp_err_t esp_avrc_ct_send_set_absolute_volume_cmd(unsigned char* bda, uint8_t volume);
typedef struct { uint16_t bits; } esp_avrc_rn_evt_cap_mask_t;
typedef union { int _d; } esp_avrc_rn_param_t;
