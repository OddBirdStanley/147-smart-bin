/*
 * http_server.h - the HTTP API of docs/API.md on port 80.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

#define HTTP_SERVER_PORT 80

esp_err_t http_server_start(void);

/* Open /stream connections right now. */
unsigned http_server_stream_clients(void);
