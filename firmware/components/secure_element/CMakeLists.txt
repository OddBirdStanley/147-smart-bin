# secure_element: read-only ATECC608A access on board_i2c_bus().
#
# CONFIG_SMARTBIN_SE_ENABLE (default off) is the switch. Off: only the
# stubs in secure_element.c build, and se_proto.c is left out entirely.
# Deliberately no dependency on esp-cryptoauthlib or on the legacy "driver"
# component (docs/security.md, "Driver choice"). esp_driver_spi is listed
# only because board.h includes driver/spi_master.h.
set(srcs "secure_element.c")
if(CONFIG_SMARTBIN_SE_ENABLE)
    list(APPEND srcs "se_proto.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES board esp_driver_i2c esp_driver_spi
)
