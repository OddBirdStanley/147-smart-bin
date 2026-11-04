# Arducam SPI camera driver: camera_driver_arducam_mini_2mp_plus (declared
# in camera.h). The Arducam Mega driver was removed on 2026-11-04 (owner:
# Mini 2MP Plus only); it is in git history at a178ea9.
#
# ov2640_tables.cpp compiles Arducam's OV2640 tables, vendored unmodified in
# third_party/arducam-pico-spi-cam/ (see THIRD_PARTY.md). It is C++ because
# the vendored header is not valid C. compat/ provides the one type that
# header expects from Arducam's ArduCAM.h.
idf_component_register(
    SRCS "arducam_spi.c"
         "arducam_mini_2mp_plus.c"
         "ov2640_tables.cpp"
    PRIV_INCLUDE_DIRS "." "compat"
    REQUIRES camera board esp_driver_spi esp_driver_i2c esp_driver_gpio esp_timer)
