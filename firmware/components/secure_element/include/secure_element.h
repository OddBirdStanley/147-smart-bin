/*
 * secure_element.h - ATECC608A access (frozen contract, see docs/PLAN.md).
 *
 * Everything here is read-only. Nothing in this component may write the
 * config or data zones, lock anything, or generate keys: locking is
 * irreversible and is the owner's decision (docs/QUESTIONS.md).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool present;          /* the chip answered on the board I2C bus */
    uint8_t i2c_addr;      /* 7-bit address it answered on */
    uint8_t revision[4];   /* from the Info command */
    uint8_t serial[9];
    bool config_locked;
    bool data_locked;
    const char *variant;   /* best guess: "TNGTLS", "TFLXTLS", "unprovisioned", "unknown" */
} se_info_t;

/*
 * Probe the chip on board_i2c_bus() (call after board_init()). Returns
 * ESP_ERR_NOT_FOUND when nothing answers; the firmware keeps running.
 */
esp_err_t se_init(void);

/* Copy of the last probe result; present == false before or without se_init(). */
void se_get_info(se_info_t *out);

/* P-256 public key of a private-key slot, 64 bytes X||Y. Read-only. */
esp_err_t se_get_pubkey(uint16_t slot, uint8_t pubkey[64]);
