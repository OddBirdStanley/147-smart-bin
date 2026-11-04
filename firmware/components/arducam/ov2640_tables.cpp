/*
 * ov2640_tables.cpp - compile Arducam's OV2640 tables and export the ones
 * the Mini 2MP Plus driver uses (see ov2640_tables.h).
 *
 * Written for this project; the tables are Arducam's, vendored unmodified.
 * This is the firmware's only C++ file, and it holds data only (no code, no
 * exceptions, no RTTI, no static constructors). It is C++ because the
 * vendored header is: OV2640_SVGA is defined as "OV2640_SVGA[] { ... }",
 * brace initialisation without "=", which is valid C++ but not valid C.
 * Keeping upstream's file unmodified is the point of vendoring it, so it is
 * compiled as C++ here rather than patched.
 *
 * In C++ the header's namespace-scope const arrays have internal linkage, so
 * only the pointers below leave this file. The tables this driver does not
 * use (OV2640_QVGA, OV2640_SVGA, other JPEG sizes) stay internal and unused.
 */
#include "ov2640_tables.h"

/* Its #include "ArduCAM.h" resolves to compat/ArduCAM.h. */
#include "third_party/arducam-pico-spi-cam/ov2640_regs.h"

const struct sensor_reg *const ov2640_tbl_jpeg_init = OV2640_JPEG_INIT;
const struct sensor_reg *const ov2640_tbl_yuv422 = OV2640_YUV422;
const struct sensor_reg *const ov2640_tbl_jpeg = OV2640_JPEG;
const struct sensor_reg *const ov2640_tbl_320x240 = OV2640_320x240_JPEG;
const struct sensor_reg *const ov2640_tbl_640x480 = OV2640_640x480_JPEG;
const struct sensor_reg *const ov2640_tbl_800x600 = OV2640_800x600_JPEG;
const struct sensor_reg *const ov2640_tbl_1600x1200 = OV2640_1600x1200_JPEG;
