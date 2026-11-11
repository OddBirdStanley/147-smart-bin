/*
 * frames.h - the capture task and the latest frame (PLAN D8).
 *
 * One task is the only caller of the camera. It fills two frame buffers in
 * turn; readers take a reference to the newest frame while they send it, and
 * the task never overwrites a buffer a reader holds. So a reader never sees a
 * frame change under it, and a slow reader can pause capture only until its
 * send timeout drops it.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

struct CameraStatus {
    const char *model;
    bool ok;               /* initialised and capturing */
    const char *error;     /* nullptr, "starting", or an esp_err name */
    uint16_t width;
    uint16_t height;
    uint32_t fps_x10;      /* measured over the last 3 s, times ten */
    uint32_t frames;       /* frames published */
    uint32_t dropped;      /* captures that lost a frame */
    uint32_t last_frame_bytes;
    uint32_t frame_buf_bytes;
    bool frame_buf_psram;
};

struct Frame {
    const uint8_t *data;
    size_t len;
    uint32_t seq;          /* 1, 2, 3 ...; never 0 */
    int64_t ts_us;         /* esp_timer time when the capture finished */
    int slot;              /* internal; -1 when not held */
};

/* Allocate both buffers (call before WiFi, while the heap is unfragmented)
 * and start the capture task. false when out of memory. */
bool framesStart();

CameraStatus cameraStatus();

/* Init failed, or captures keep failing. Not true while still starting. */
bool cameraInError();

/* The seq of the newest frame, 0 before the first one. Waiting with
 * frameWait(frameLatestSeq(), ...) gives the first frame captured after
 * this call. */
uint32_t frameLatestSeq();

/* Wait up to timeout_ms for a frame whose seq is not after_seq (pass the
 * last seq the client got, or 0 for any frame). On true, f is held until
 * frameRelease(). */
bool frameWait(uint32_t after_seq, uint32_t timeout_ms, Frame &f);
void frameRelease(Frame &f);
