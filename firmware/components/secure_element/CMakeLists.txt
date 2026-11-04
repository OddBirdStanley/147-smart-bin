# secure_element: read-only ATECC608A access on board_i2c_bus().
#
# Both sources always build. secure_element.c holds stubs when
# CONFIG_SMARTBIN_SE_ENABLE is off, so the component links either way.
# Deliberately no dependency on esp-cryptoauthlib or on the legacy "driver"
# component (docs/security.md, "Driver choice"). esp_driver_spi is listed
# only because board.h includes driver/spi_master.h.
idf_component_register(
    SRCS "secure_element.c" "se_proto.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES board esp_driver_i2c esp_driver_spi
)
