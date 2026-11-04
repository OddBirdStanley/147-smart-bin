/*
 * status_json.h - /api/status body (docs/API.md) from a plain snapshot.
 *
 * Pure C with no ESP-IDF dependency; status.c fills the snapshot on the
 * device and firmware/test_host tests the formatting on the host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Large enough for any snapshot (worst case is an SSID of 32 control bytes). */
#define STATUS_JSON_MAX 1536

typedef struct {
    /* device */
    const char *name;
    const char *fw_version;
    const char *idf_version;
    const char *chip;
    uint32_t uptime_s;
    uint32_t free_heap;
    uint32_t min_free_heap;        /* extra field */
    uint32_t largest_free_block;   /* extra field: internal 8-bit RAM */

    /* wifi */
    const char *wifi_mode;         /* "sta" or "ap" */
    const char *ssid;              /* NULL -> null */
    const char *ip;                /* NULL -> null */
    bool rssi_valid;               /* false -> "rssi": null */
    int rssi;

    /* camera */
    const char *cam_model;
    bool cam_ok;
    const char *cam_error;         /* NULL -> null */
    uint16_t width;
    uint16_t height;
    uint32_t fps_x10;              /* measured fps times ten */
    uint32_t frames;
    uint32_t dropped;
    uint32_t last_frame_bytes;
    uint32_t frame_buf_bytes;      /* extra field */
    bool frame_buf_psram;          /* extra field */

    /* stream */
    unsigned clients;
    unsigned max_clients;

    /* se */
    bool se_enabled;
    bool se_present;
    uint8_t se_i2c_addr;
    uint8_t se_revision[4];
    uint8_t se_serial[9];
    bool se_config_locked;
    bool se_data_locked;
    const char *se_variant;        /* NULL -> null */
} status_snapshot_t;

/*
 * Write the JSON document (one line, NUL-terminated) into buf.
 * Returns its length, or -1 if cap is too small (buf is then unusable).
 */
int status_json_format(char *buf, size_t cap, const status_snapshot_t *s);
