/*
 * se.h - read-only ATECC608A probe (PLAN D6; built only with
 * SMARTBIN_SE_ENABLE).
 *
 * It wakes the chip, finds its address and reads Info (revision) and the
 * config zone (serial number, lock state). It never writes a zone, locks,
 * generates keys or sends any other command; docs/security.md has the
 * complete list of what goes on the bus.
 */
#pragma once

#include <stdint.h>

struct SeInfo {
    bool present;          /* a chip answered like an ATECC608 */
    uint8_t i2c_addr;      /* 7-bit */
    uint8_t revision[4];
    uint8_t serial[9];
    bool config_locked;
    bool data_locked;
    const char *variant;   /* a guess: "TNGTLS", "TFLXTLS", "unprovisioned", "unknown" */
};

/* Probe once at boot, after Wire.begin() and before the camera starts. */
void seProbe();

/* The probe result; present is false before seProbe() or when nothing answered. */
const SeInfo &seInfo();

bool seSigningInit();