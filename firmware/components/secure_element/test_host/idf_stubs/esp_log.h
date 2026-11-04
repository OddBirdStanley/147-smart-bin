/* Host stand-in for ESP-IDF esp_log.h. Silent unless built with -DSE_TEST_VERBOSE. */
#pragma once
#include <stdio.h>
#ifdef SE_TEST_VERBOSE
#define SE_STUB_LOG(lvl, tag, fmt, ...) printf(lvl " (%s) " fmt "\n", tag, ##__VA_ARGS__)
#else
#define SE_STUB_LOG(lvl, tag, fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); (void)(tag); } while (0)
#endif
#define ESP_LOGE(tag, fmt, ...) SE_STUB_LOG("E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) SE_STUB_LOG("W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) SE_STUB_LOG("I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) SE_STUB_LOG("D", tag, fmt, ##__VA_ARGS__)
