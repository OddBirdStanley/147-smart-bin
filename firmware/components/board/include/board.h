/*
 * board.h - shared bus ownership (frozen contract, see docs/PLAN.md).
 *
 * board owns the one I2C master bus (driver/i2c_master.h, the new driver;
 * the legacy driver/i2c.h must not be linked, it aborts at startup next to
 * the new one) and the one SPI bus. Drivers attach their own devices to
 * these buses; they never install bus drivers themselves.
 */
#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"

/*
 * Initialise both buses from the Kconfig pins. Call from app_main before
 * any driver init. Later calls leave a working bus alone and retry one that
 * failed.
 * The SPI bus is set up with SPI_DMA_CH_AUTO and max_transfer_sz >= 4096,
 * so drivers read FIFOs in chunks of at most 4096 bytes.
 */
esp_err_t board_init(void);

/*
 * Shared I2C bus; NULL before board_init() or if its init failed. Use
 * i2c_master_bus_add_device(). The new driver sets the clock per device, so
 * each driver passes CONFIG_SMARTBIN_I2C_FREQ_HZ as scl_speed_hz.
 */
i2c_master_bus_handle_t board_i2c_bus(void);

/* SPI host whose bus is already initialised. Use spi_bus_add_device(). */
spi_host_device_t board_spi_host(void);
