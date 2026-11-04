# Shared bus ownership: one I2C master bus (new driver/i2c_master.h) and one
# SPI bus. board.h includes the I2C and SPI driver headers, so those two are
# public requirements.
idf_component_register(
    SRCS "board.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c esp_driver_spi
    PRIV_REQUIRES esp_driver_gpio
)
