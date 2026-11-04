/*
 * status.h - gather the device state for /api/status.
 */
#pragma once

#include <stddef.h>

/* Format the /api/status JSON into buf. Returns its length, or -1. */
int status_build_json(char *buf, size_t cap);
