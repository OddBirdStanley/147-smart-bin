/*
 * fps_meter.h - frame rate measured over a sliding time window.
 *
 * Pure C with no ESP-IDF dependency (tested by firmware/test_host).
 * Not thread-safe; the caller holds its own lock.
 */
#pragma once

#include <stdint.h>

#define FPS_METER_SLOTS 64

typedef struct {
    int64_t ts[FPS_METER_SLOTS];
    unsigned head;   /* next slot to write */
    unsigned count;  /* valid entries, <= FPS_METER_SLOTS */
} fps_meter_t;

void fps_meter_reset(fps_meter_t *m);

/* Record one frame at ts_us (monotonic, microseconds). */
void fps_meter_add(fps_meter_t *m, int64_t ts_us);

/*
 * Frames per second times ten, over the frames in (now_us - window_us,
 * now_us]: (n - 1) intervals divided by (now - oldest). It reads slightly
 * low in steady state (by at most one frame interval over the window) and
 * falls to 0 once no frame arrived for window_us.
 */
uint32_t fps_meter_x10(const fps_meter_t *m, int64_t now_us, int64_t window_us);
