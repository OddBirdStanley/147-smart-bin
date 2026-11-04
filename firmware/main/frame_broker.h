/*
 * frame_broker.h - two frame buffers between the capture task and readers
 * (PLAN D8).
 *
 * One writer (the capture task) and any number of readers. A reader holds
 * a reference to the latest published frame while it sends it; the writer
 * only reuses a buffer that no reader holds, so a reader never sees a frame
 * change under it. With two buffers that means a slow reader slows capture
 * down (bounded by the stream send timeout, after which the reader drops).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Readers that may block in frame_broker_wait_newer() use ids 0..15. */
#define FRAME_BROKER_MAX_READERS 16

typedef struct {
    const uint8_t *data;
    size_t len;
    uint32_t seq;    /* 1, 2, 3 ... (0 means "none yet") */
    int64_t ts_us;   /* esp_timer time when capture() returned */
    int slot;        /* internal; -1 when released */
} frame_ref_t;

/*
 * Allocate both buffers of buf_size bytes: in PSRAM when the build enables
 * it (CONFIG_SPIRAM), otherwise in internal RAM. Call once, early (before
 * WiFi), while the heap still has large free blocks.
 */
esp_err_t frame_broker_init(size_t buf_size);
size_t frame_broker_buf_size(void);
bool frame_broker_in_psram(void);

/*
 * Writer side (one task only). begin_write() returns the buffer to fill
 * and blocks while a reader still holds it. commit() publishes it. If the
 * capture failed, just call begin_write() again.
 */
uint8_t *frame_broker_begin_write(size_t *cap);
void frame_broker_commit(size_t len, int64_t ts_us);

/* Latest frame, without waiting. false if nothing was published yet. */
bool frame_broker_get_latest(frame_ref_t *out);

/*
 * Wait up to timeout_ms for a frame whose seq differs from after_seq
 * (pass the seq of the frame the client got last, or 0). reader_id is
 * unique per concurrent waiter, < FRAME_BROKER_MAX_READERS.
 */
bool frame_broker_wait_newer(uint32_t after_seq, unsigned reader_id, uint32_t timeout_ms,
                             frame_ref_t *out);

/* Drop a reference from get_latest()/wait_newer(). Safe to call twice. */
void frame_broker_release(frame_ref_t *ref);
