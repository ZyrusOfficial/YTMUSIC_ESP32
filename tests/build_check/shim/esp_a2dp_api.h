#pragma once
#include "esp_err.h"
#include "esp_bt_defs.h"
typedef enum {
  ESP_A2D_CONNECTION_STATE_DISCONNECTED = 0,
  ESP_A2D_CONNECTION_STATE_CONNECTING,
  ESP_A2D_CONNECTION_STATE_CONNECTED,
  ESP_A2D_CONNECTION_STATE_DISCONNECTING
} esp_a2d_connection_state_t;
typedef enum {
  ESP_A2D_AUDIO_STATE_REMOTE_SUSPEND = 0,
  ESP_A2D_AUDIO_STATE_SUSPEND = 0,
  ESP_A2D_AUDIO_STATE_STOPPED,
  ESP_A2D_AUDIO_STATE_STARTED
} esp_a2d_audio_state_t;

typedef enum { ESP_A2D_PROF_STATE_EVT = 0, ESP_A2D_CONNECTION_STATE_EVT, ESP_A2D_AUDIO_STATE_EVT, ESP_A2D_REPORT_SNK_DELAY_EVT, ESP_A2D_MAX } esp_a2d_cb_event_t;
typedef union { int _dummy; } esp_a2d_cb_param_t;
esp_err_t esp_a2d_source_connect(esp_bd_addr_t bd_addr);
esp_err_t esp_a2d_source_disconnect(esp_bd_addr_t bd_addr);
