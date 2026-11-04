/*
 * compat/ArduCAM.h - stand-in for Arducam's PICO_SPI_CAM C/ArduCAM/ArduCAM.h.
 *
 * Written for this project. The vendored, unmodified
 * third_party/arducam-pico-spi-cam/ov2640_regs.h starts with
 * #include "ArduCAM.h". Upstream's header pulls in the Raspberry Pi Pico SDK,
 * which this firmware does not have. The tables need only struct sensor_reg,
 * so this file provides just that, with the same members and types as
 * upstream (two uint16_t, register then value).
 *
 * Only the arducam component's private include path has this directory;
 * nothing outside the component sees it.
 */
#pragma once

#include <stdint.h>

struct sensor_reg {
    uint16_t reg;
    uint16_t val;
};
