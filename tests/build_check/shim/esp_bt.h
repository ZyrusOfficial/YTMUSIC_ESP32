#pragma once
#include "esp_err.h"
typedef enum { ESP_BT_MODE_IDLE = 0, ESP_BT_MODE_BLE, ESP_BT_MODE_CLASSIC_BT, ESP_BT_MODE_BTDM } esp_bt_mode_t;
typedef enum { ESP_BT_PIN_TYPE_VARIABLE = 0, ESP_BT_PIN_TYPE_FIXED } esp_bt_pin_type_t;
typedef uint8_t esp_bt_pin_code_t[16];
#define ESP_BT_COD_SRVC_RENDERING 0x00040000
#define ESP_BT_COD_SRVC_AUDIO 0x00020000
#define ESP_BT_COD_SRVC_TELEPHONY 0x00400000
