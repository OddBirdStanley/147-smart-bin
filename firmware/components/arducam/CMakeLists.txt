# Arducam SPI camera driver: camera_driver_arducam_mini_2mp_plus (declared
# in camera.h). The Arducam Mega driver was removed on 2026-11-04 (owner:
# Mini 2MP Plus only); it is in git history at a178ea9.
idf_component_register(
    SRCS "arducam_spi.c"
         "arducam_mini_2mp_plus.c"
    PRIV_INCLUDE_DIRS "."
    REQUIRES camera board esp_driver_spi esp_driver_i2c esp_driver_gpio esp_timer)
