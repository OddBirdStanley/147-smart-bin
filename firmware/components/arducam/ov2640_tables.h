/*
 * ov2640_tables.h - the Arducam OV2640 tables the Mini 2MP Plus driver uses
 * (private to this component).
 *
 * The tables themselves are Arducam's, vendored unmodified in
 * third_party/arducam-pico-spi-cam/ov2640_regs.h (0BSD-style licence, see
 * THIRD_PARTY.md). ov2640_tables.cpp compiles that header and exports these
 * pointers with C linkage.
 *
 * Each table is a list of {register, value} pairs. Register 0xFF is the
 * OV2640's bank select (0 = DSP, 1 = sensor), so bank switches are ordinary
 * entries. A table ends with the entry {0xFF, 0xFF}. Arducam's own writer
 * (wrSensorRegs8_8) sends that end entry to the sensor too, and so does
 * ours; see ov2640_write_list() in arducam_mini_2mp_plus.c. Note that
 * OV2640_YUV422 contains a {0x00, 0x00} entry before its end, so a writer
 * must not stop at {0, 0}.
 */
#pragma once

#include "ArduCAM.h" /* compat/: struct sensor_reg */

#ifdef __cplusplus
extern "C" {
#endif

/* Arducam's InitCAM() for the OV2640 in JPEG mode writes these, in order. */
extern const struct sensor_reg *const ov2640_tbl_jpeg_init; /* OV2640_JPEG_INIT */
extern const struct sensor_reg *const ov2640_tbl_yuv422;    /* OV2640_YUV422 */
extern const struct sensor_reg *const ov2640_tbl_jpeg;      /* OV2640_JPEG */

/* OV2640_set_JPEG_size() writes one of these. */
extern const struct sensor_reg *const ov2640_tbl_320x240;   /* OV2640_320x240_JPEG */
extern const struct sensor_reg *const ov2640_tbl_640x480;   /* OV2640_640x480_JPEG */
extern const struct sensor_reg *const ov2640_tbl_800x600;   /* OV2640_800x600_JPEG */
extern const struct sensor_reg *const ov2640_tbl_1600x1200; /* OV2640_1600x1200_JPEG */

#ifdef __cplusplus
}
#endif
