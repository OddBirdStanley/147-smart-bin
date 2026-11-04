/*
 * camera_task.h - the one capture task (PLAN D8) and the camera's state.
 *
 * The task is the only caller of the selected camera driver. It retries
 * init every few seconds when the camera does not come up, and the rest of
 * the firmware keeps running meanwhile.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    const char *model;        /* driver name */
    bool ok;                  /* initialised and capturing */
    const char *error;        /* NULL, "starting", or an esp_err name */
    uint16_t width;
    uint16_t height;
    uint32_t fps_x10;         /* measured over the last 3 s, times ten */
    uint32_t frames;          /* frames published */
    uint32_t dropped;         /* captures that lost a frame (error, too big, bad JPEG) */
    uint32_t last_frame_bytes;
    size_t frame_buf_size;
    bool frame_buf_psram;
} camera_status_t;

/* Allocate the frame buffers and start the capture task. */
esp_err_t camera_task_start(void);

void camera_get_status(camera_status_t *out);

/*
 * True while the camera is in error (init failed, or captures keep
 * failing). Not true while it is still starting.
 */
bool camera_in_error(void);
