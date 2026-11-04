/*
 * mdns_svc.h - <hostname>.local and an _http._tcp service (espressif/mdns).
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

/* Call after wifi_start(); netifs that are already up are picked up. */
esp_err_t mdns_svc_start(uint16_t http_port);
