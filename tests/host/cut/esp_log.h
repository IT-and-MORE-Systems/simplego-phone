#pragma once
#include "cut_port.h"
#define ESP_LOGE(t, ...) ((void)cut_log("E", t, __VA_ARGS__))
#define ESP_LOGW(t, ...) ((void)cut_log("W", t, __VA_ARGS__))
#define ESP_LOGI(t, ...) ((void)cut_log("I", t, __VA_ARGS__))
#define ESP_LOGD(t, ...) ((void)0)
#define ESP_LOGV(t, ...) ((void)0)
#define ESP_LOG_INFO 3
#define ESP_LOG_BUFFER_HEX_LEVEL(t, b, n, l) ((void)0)
#define ESP_LOG_BUFFER_HEX(t, b, n) ((void)0)
