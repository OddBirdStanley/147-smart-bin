# Arducam SPI camera drivers: camera_driver_arducam_mini_2mp_plus and
# camera_driver_arducam_mega (declared in camera.h). Both are always built;
# the firmware references the one selected in menuconfig and the linker drops
# the other.
idf_component_register(
    SRCS "arducam_spi.c"
         "arducam_mini_2mp_plus.c"
         "arducam_mega.c"
    PRIV_INCLUDE_DIRS "."
    REQUIRES camera board esp_driver_spi esp_driver_i2c esp_driver_gpio esp_timer)
