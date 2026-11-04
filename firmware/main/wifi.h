/*
 * wifi.h - join the configured network (STA), or fall back to the bin's own
 * access point (AP).
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

typedef struct {
    const char *mode;  /* "sta", "ap" or "off" */
    char ssid[33];     /* STA: the network joined; AP: the bin's own SSID */
    char ip[16];       /* dotted quad; "0.0.0.0" while STA has no address */
    bool connected;    /* STA: associated and has an address; AP: true */
    bool rssi_valid;   /* STA and connected */
    int rssi;
} wifi_status_t;

/*
 * Initialise netif, the default event loop and WiFi, then block until STA
 * has an IP address or the STA timeout passed (then the AP is started).
 * With no STA SSID configured, starts the AP straight away.
 */
esp_err_t wifi_start(void);

void wifi_get_status(wifi_status_t *out);
