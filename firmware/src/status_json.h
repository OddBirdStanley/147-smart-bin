/*
 * status_json.h - the /api/status body (docs/API.md) from a plain snapshot.
 * No Arduino dependency, so test_host/ builds and checks it with host g++.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "frames.h"
#include "se.h"

/* Large enough for any snapshot; the worst case is an SSID of 32 control
 * bytes, each escaped as \u00XX. */
constexpr size_t kStatusJsonMax = 1536;

struct StatusDoc {
    const char *name;
    const char *fw_version;
    const char *idf_version;
    const char *chip;
    uint32_t uptime_s;
    uint32_t free_heap;
    uint32_t min_free_heap;      /* extra field */
    uint32_t largest_free_block; /* extra field: internal RAM */

    const char *wifi_mode;       /* "sta" or "ap" */
    const char *ssid;            /* nullptr -> null */
    const char *ip;              /* nullptr -> null */
    bool rssi_valid;             /* false -> "rssi": null */
    int rssi;

    CameraStatus cam;
    unsigned clients;
    unsigned max_clients;

    bool se_enabled;             /* false -> "se": {"enabled": false} */
    SeInfo se;
};

/* One line of JSON into buf; returns its length, or -1 if cap is too small. */
int statusJson(char *buf, size_t cap, const StatusDoc &s);
