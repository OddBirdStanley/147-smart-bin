/*
 * camera.h - camera driver interface (frozen contract, see docs/PLAN.md).
 *
 * One driver is selected at build time (Kconfig SMARTBIN_CAMERA_MODEL).
 * The firmware's capture task is the only caller: drivers are never
 * called concurrently and need no locking of their own.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    CAMERA_FS_QVGA, /* 320x240 */
    CAMERA_FS_VGA,  /* 640x480 */
    CAMERA_FS_SVGA, /* 800x600 */
    CAMERA_FS_UXGA, /* 1600x1200 */
} camera_framesize_t;

typedef enum {
    CAMERA_QUALITY_HIGH,
    CAMERA_QUALITY_DEFAULT,
    CAMERA_QUALITY_LOW,
} camera_quality_t;

typedef struct {
    camera_framesize_t framesize;
    camera_quality_t quality;
} camera_config_t;

typedef struct {
    /*
     * Human-readable model, e.g. "Arducam Mini 2MP Plus (OV2640)". A driver
     * may refine it during init (e.g. the detected sensor), so read it after
     * init.
     */
    const char *name;

    /*
     * Probe the hardware and configure it. Called once, after board_init(),
     * before any capture. ESP_ERR_NOT_FOUND when the camera does not answer;
     * ESP_ERR_NOT_SUPPORTED when cfg asks for a size the model cannot do.
     */
    esp_err_t (*init)(const camera_config_t *cfg);

    /*
     * Capture one JPEG frame into buf (capacity cap). On success *len is the
     * byte count and the data starts with FF D8 and ends with FF D9 (trailing
     * FIFO padding stripped). ESP_ERR_INVALID_SIZE when the frame does not fit
     * (the frame is dropped). ESP_ERR_TIMEOUT when the camera never finished.
     * ESP_ERR_INVALID_RESPONSE when the data is not a whole JPEG (dropped).
     * Blocking.
     */
    esp_err_t (*capture)(uint8_t *buf, size_t cap, size_t *len);

    /* Optional, may be NULL. */
    void (*deinit)(void);
} camera_driver_t;

/* Implemented by components/testpattern (L1). */
extern const camera_driver_t camera_driver_testpattern;
/* Implemented by components/arducam (L2). */
extern const camera_driver_t camera_driver_arducam_mini_2mp_plus;
extern const camera_driver_t camera_driver_arducam_mega;

static inline uint16_t camera_framesize_width(camera_framesize_t fs)
{
    switch (fs) {
    case CAMERA_FS_QVGA: return 320;
    case CAMERA_FS_VGA:  return 640;
    case CAMERA_FS_SVGA: return 800;
    case CAMERA_FS_UXGA: return 1600;
    }
    return 0;
}

static inline uint16_t camera_framesize_height(camera_framesize_t fs)
{
    switch (fs) {
    case CAMERA_FS_QVGA: return 240;
    case CAMERA_FS_VGA:  return 480;
    case CAMERA_FS_SVGA: return 600;
    case CAMERA_FS_UXGA: return 1200;
    }
    return 0;
}
