#pragma once
#include <stdio.h>
#include <assert.h>
#define ESP_LOGE(tag, fmt, ...) printf(fmt "\n", ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) printf(fmt "\n", ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) printf(fmt "\n", ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) printf(fmt "\n", ##__VA_ARGS__)
#define ESP_LOGV(tag, fmt, ...) printf(fmt "\n", ##__VA_ARGS__)
