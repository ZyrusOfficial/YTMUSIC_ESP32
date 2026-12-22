#pragma once
#include "esp_err.h"
#include "esp_bt_defs.h"
typedef enum { ESP_BT_INQ_MODE_GENERAL_INQUIRY = 0, ESP_BT_INQ_MODE_LIMITED_INQUIRY } esp_bt_inq_mode_t;
esp_err_t esp_bt_gap_start_discovery(esp_bt_inq_mode_t mode, uint8_t inq_len, uint8_t num_rsps);
esp_err_t esp_bt_gap_cancel_discovery(void);
esp_err_t esp_bt_gap_set_scan_mode(bool connectable, bool discoverable);
typedef enum { ESP_BT_GAP_CB_EVENT_0 = 0, ESP_BT_GAP_CB_EVENT_MAX } esp_bt_gap_cb_event_t;
typedef union { int _dummy; } esp_bt_gap_cb_param_t;
typedef enum { ESP_BT_GAP_DISCOVERY_STOPPED = 0, ESP_BT_GAP_DISCOVERY_STARTED } esp_bt_gap_discovery_state_t;
typedef enum { ESP_BT_NON_DISCOVERABLE = 0, ESP_BT_LIMITED_DISCOVERABLE, ESP_BT_GENERAL_DISCOVERABLE } esp_bt_discovery_mode_t;
#define ESP_BT_GAP_MAX_BDNAME_LEN 248
