/*
 * http.h - docs/API.md on port 80: /, /stream, /capture, /api/status.
 */
#pragma once

#include <stdint.h>

/* Listen on port 80. Call once WiFi is up. */
bool httpStart();

/* Wait up to wait_ms for one connection and answer it. Call from loop(). */
void httpPoll(uint32_t wait_ms);
