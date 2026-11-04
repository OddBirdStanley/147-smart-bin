/*
 * status.c - fill a status_snapshot_t from the running firmware and format
 * it with status_json.c (snprintf-based, no cJSON dependency).
 */
#include "status.h"

#include <string.h>

#include "camera_task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "http_server.h"
#include "sdkconfig.h"
#include "status_json.h"
#include "wifi.h"

#if CONFIG_SMARTBIN_SE_ENABLE
#include "secure_element.h"
#endif

int status_build_json(char *buf, size_t cap)
{
    status_snapshot_t s;
    memset(&s, 0, sizeof(s));

    const esp_app_desc_t *app = esp_app_get_description();
    s.name = CONFIG_SMARTBIN_HOSTNAME;
    s.fw_version = app->version;
    s.idf_version = esp_get_idf_version();
    s.chip = CONFIG_IDF_TARGET;
    s.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s.free_heap = esp_get_free_heap_size();
    s.min_free_heap = esp_get_minimum_free_heap_size();
    s.largest_free_block =
        (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    wifi_status_t w;
    wifi_get_status(&w);
    s.wifi_mode = w.mode;
    s.ssid = w.ssid;
    s.ip = w.ip;
    s.rssi_valid = w.rssi_valid;
    s.rssi = w.rssi;

    camera_status_t c;
    camera_get_status(&c);
    s.cam_model = c.model;
    s.cam_ok = c.ok;
    s.cam_error = c.error;
    s.width = c.width;
    s.height = c.height;
    s.fps_x10 = c.fps_x10;
    s.frames = c.frames;
    s.dropped = c.dropped;
    s.last_frame_bytes = c.last_frame_bytes;
    s.frame_buf_bytes = (uint32_t)c.frame_buf_size;
    s.frame_buf_psram = c.frame_buf_psram;

    s.clients = http_server_stream_clients();
    s.max_clients = CONFIG_SMARTBIN_STREAM_MAX_CLIENTS;

#if CONFIG_SMARTBIN_SE_ENABLE
    se_info_t se;
    memset(&se, 0, sizeof(se));
    se_get_info(&se);
    s.se_enabled = true;
    s.se_present = se.present;
    s.se_i2c_addr = se.i2c_addr;
    memcpy(s.se_revision, se.revision, sizeof(s.se_revision));
    memcpy(s.se_serial, se.serial, sizeof(s.se_serial));
    s.se_config_locked = se.config_locked;
    s.se_data_locked = se.data_locked;
    s.se_variant = se.variant;
#else
    s.se_enabled = false;
#endif

    return status_json_format(buf, cap, &s);
}
