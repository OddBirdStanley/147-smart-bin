/*
 * arducam_spi.h - SPI access to an Arducam FIFO controller (private to this
 * component).
 *
 * The Mini 2MP Plus puts a small controller (the ArduChip CPLD) on SPI, in
 * front of the OV2640 and an 8 MB frame FIFO. Its framing:
 *   register write: CS low, (addr | 0x80), value, CS high
 *   register read:  CS low, addr, [read_dummy bytes], value, CS high
 *   FIFO burst:     CS low, 0x3C, [burst_dummy bytes], data..., CS high
 * The Mini uses no dummy bytes; the parameters stay so that another Arducam
 * SPI module could reuse this layer. The register map and capture flow live
 * in arducam_mini_2mp_plus.c.
 *
 * One module is attached at a time. Not thread-safe: camera.h guarantees a
 * single caller.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* Largest single SPI transfer. board.h guarantees max_transfer_sz >= 4096. */
#define ARDUCAM_SPI_CHUNK 4096

/* Burst FIFO read command of the ArduChip. */
#define ARDUCAM_CMD_BURST_FIFO_READ 0x3C

typedef struct {
    const char *tag;     /* log tag of the calling driver */
    uint8_t read_dummy;  /* dummy bytes between address and value on a read */
    uint8_t burst_dummy; /* dummy bytes after the burst command */
} arducam_spi_proto_t;

/*
 * Attach the module to the board's SPI bus (CS = CONFIG_SMARTBIN_PIN_CAM_CS,
 * clock = CONFIG_SMARTBIN_CAM_SPI_CLOCK_HZ) and allocate the one DMA bounce
 * buffer. ESP_ERR_INVALID_STATE if something is already attached.
 */
esp_err_t arducam_spi_attach(const arducam_spi_proto_t *proto);

/* Remove the device and free the bounce buffer. Safe to call when detached. */
void arducam_spi_detach(void);

esp_err_t arducam_spi_write_reg(uint8_t addr, uint8_t val);
esp_err_t arducam_spi_read_reg(uint8_t addr, uint8_t *val);

/*
 * Poll register addr until (value & mask) == want. ESP_ERR_TIMEOUT after
 * timeout_ms. Spins briefly, then sleeps one tick between reads so the
 * capture task does not starve WiFi or HTTP.
 */
esp_err_t arducam_spi_wait_reg(uint8_t addr, uint8_t mask, uint8_t want, uint32_t timeout_ms);

/*
 * Burst-read one JPEG frame of fifo_len bytes (as reported by the module)
 * into buf. On success buf[0..*len) starts with FF D8 and ends with FF D9;
 * whatever the FIFO holds after FF D9 is not copied out.
 *
 *   ESP_ERR_INVALID_SIZE      the JPEG did not end within cap bytes
 *   ESP_ERR_INVALID_RESPONSE  no FF D8 near the start, or no FF D9 in a FIFO
 *                             that fit in buf (a corrupt frame)
 */
esp_err_t arducam_spi_read_jpeg(uint32_t fifo_len, uint8_t *buf, size_t cap, size_t *len);
