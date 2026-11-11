/*
 * frames.cpp - see frames.h.
 *
 * All shared state sits behind one spinlock, held for a few assignments at a
 * time. Waiting is polling every 5 ms instead of events: there is one writer
 * and a few readers, and 5 ms is small next to a frame time of about 100 ms
 * (an estimate for 320x240).
 */
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <soc/soc_memory_types.h>
#include <stdlib.h>

#include "camera.h"
#include "config.h"
#include "frames.h"

namespace {

constexpr uint32_t kRetryMs = 5000;      /* init retry interval */
constexpr unsigned kFailLimit = 5;       /* failed captures in a row -> error, re-init */
constexpr uint32_t kPollMs = 5;
constexpr int64_t kFpsWindowUs = 3000000;
constexpr uint32_t kStack = 4096;

struct Slot {
    uint8_t *buf;
    size_t len;
    uint32_t seq;
    int64_t ts_us;
    int readers;
};

enum State { STARTING, RUNNING, FAILED };

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
Slot s_slot[2];
int s_latest = -1; /* slot of the newest frame; changes only on the capture task */
uint32_t s_seq;    /* also the count of published frames */
State s_state = STARTING;
esp_err_t s_err;
uint32_t s_dropped;
uint32_t s_fps_x10;
int64_t s_fps_start; /* first frame of the current fps window */
uint32_t s_fps_count;

void setState(State st, esp_err_t err)
{
    portENTER_CRITICAL(&s_mux);
    s_state = st;
    s_err = err;
    portEXIT_CRITICAL(&s_mux);
}

/* The buffer to fill: never the published one, and only once no reader still
 * sends it. Readers only take the published slot, so it stays free. */
int writeSlot()
{
    const int w = (s_latest == 0) ? 1 : 0;
    for (;;) {
        portENTER_CRITICAL(&s_mux);
        const bool held = s_slot[w].readers > 0;
        portEXIT_CRITICAL(&s_mux);
        if (!held) {
            return w;
        }
        delay(kPollMs);
    }
}

void publish(int w, size_t len, int64_t ts)
{
    portENTER_CRITICAL(&s_mux);
    if (s_latest < 0 || ts - s_slot[s_latest].ts_us >= kFpsWindowUs) {
        s_fps_start = ts; /* first frame, or after a gap: start a new window */
        s_fps_count = 0;
    }
    s_fps_count++;
    if (ts - s_fps_start >= kFpsWindowUs) {
        s_fps_x10 = (uint32_t)((s_fps_count - 1) * 10000000LL / (ts - s_fps_start));
        s_fps_start = ts;
        s_fps_count = 1;
    }
    if (++s_seq == 0) {
        s_seq = 1; /* 0 means "any frame" to readers */
    }
    s_slot[w].len = len;
    s_slot[w].seq = s_seq;
    s_slot[w].ts_us = ts;
    s_latest = w;
    s_state = RUNNING;
    portEXIT_CRITICAL(&s_mux);
}

bool isJpeg(const uint8_t *b, size_t len)
{
    return len >= 4 && len <= SMARTBIN_FRAME_BUF_SIZE && b[0] == 0xFF && b[1] == 0xD8 &&
           b[len - 2] == 0xFF && b[len - 1] == 0xD9;
}

void captureTask(void *)
{
    bool ready = false;
    unsigned fails = 0;
    esp_err_t logged = ESP_OK;

    for (;;) {
        if (!ready) {
            const esp_err_t err = cameraInit();
            if (err != ESP_OK) {
                if (err != logged) {
                    Serial.printf("camera: %s: init failed: %s; retrying every %u s\n",
                                  kCameraModel, esp_err_to_name(err), (unsigned)(kRetryMs / 1000));
                    logged = err;
                }
                setState(FAILED, err);
                delay(kRetryMs);
                continue;
            }
            Serial.printf("camera: %s ready (capture task stack: %u of %u bytes never used)\n",
                          kCameraModel, (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                          (unsigned)kStack);
            ready = true;
            fails = 0;
            logged = ESP_OK;
            setState(RUNNING, ESP_OK);
        }

        const int w = writeSlot();
        size_t len = 0;
        esp_err_t err = cameraCapture(s_slot[w].buf, SMARTBIN_FRAME_BUF_SIZE, &len);
        const int64_t ts = esp_timer_get_time();
        if (err == ESP_OK && !isJpeg(s_slot[w].buf, len)) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
        if (err == ESP_OK) {
            publish(w, len, ts);
            if (fails >= kFailLimit) {
                Serial.println("camera: capturing again");
            }
            fails = 0;
            continue;
        }

        portENTER_CRITICAL(&s_mux);
        s_dropped++;
        portEXIT_CRITICAL(&s_mux);
        fails++;
        if (fails == 1 || fails == kFailLimit) {
            Serial.printf("camera: capture failed: %s (%u in a row)\n", esp_err_to_name(err), fails);
        }
        if (fails < kFailLimit) {
            delay(20);
            continue;
        }
        setState(FAILED, err);
        if (err == ESP_ERR_INVALID_SIZE) {
            delay(100); /* the camera works but frames do not fit: re-init would not help */
            continue;
        }
        Serial.printf("camera: %u failed captures, re-initialising in %u s\n", fails,
                      (unsigned)(kRetryMs / 1000));
        ready = false;
        delay(kRetryMs);
    }
}

} // namespace

bool framesStart()
{
    /* Plain malloc: internal RAM on the owner's board, which has no PSRAM.
     * /api/status reports where they landed (frame_buf_psram). */
    s_slot[0].buf = (uint8_t *)malloc(SMARTBIN_FRAME_BUF_SIZE);
    s_slot[1].buf = (uint8_t *)malloc(SMARTBIN_FRAME_BUF_SIZE);
    if (s_slot[0].buf == nullptr || s_slot[1].buf == nullptr) {
        free(s_slot[0].buf);
        free(s_slot[1].buf);
        s_slot[0].buf = s_slot[1].buf = nullptr;
        Serial.printf("frames: cannot allocate 2 x %u bytes (largest free block %u)\n",
                      (unsigned)SMARTBIN_FRAME_BUF_SIZE,
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        setState(FAILED, ESP_ERR_NO_MEM);
        return false;
    }
    Serial.printf("frames: 2 buffers of %u bytes in %s\n", (unsigned)SMARTBIN_FRAME_BUF_SIZE,
                  esp_ptr_external_ram(s_slot[0].buf) ? "PSRAM" : "internal RAM");
    if (xTaskCreate(captureTask, "camera", kStack, nullptr, 2, nullptr) != pdPASS) {
        setState(FAILED, ESP_ERR_NO_MEM);
        return false;
    }
    return true;
}

CameraStatus cameraStatus()
{
    CameraStatus c = {};
    c.model = kCameraModel;
    c.width = SMARTBIN_TESTPATTERN ? 320 : SMARTBIN_FRAME_WIDTH;
    c.height = SMARTBIN_TESTPATTERN ? 240 : SMARTBIN_FRAME_HEIGHT;
    if (s_slot[0].buf != nullptr) {
        c.frame_buf_bytes = SMARTBIN_FRAME_BUF_SIZE;
        c.frame_buf_psram = esp_ptr_external_ram(s_slot[0].buf) && esp_ptr_external_ram(s_slot[1].buf);
    }
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    const State st = s_state;
    const esp_err_t err = s_err;
    c.frames = s_seq;
    c.dropped = s_dropped;
    if (s_latest >= 0) {
        c.last_frame_bytes = s_slot[s_latest].len;
        c.fps_x10 = (now - s_slot[s_latest].ts_us < kFpsWindowUs) ? s_fps_x10 : 0;
    }
    portEXIT_CRITICAL(&s_mux);
    c.ok = (st == RUNNING);
    c.error = (st == STARTING) ? "starting" : (st == FAILED) ? esp_err_to_name(err) : nullptr;
    return c;
}

bool cameraInError()
{
    portENTER_CRITICAL(&s_mux);
    const bool failed = (s_state == FAILED);
    portEXIT_CRITICAL(&s_mux);
    return failed;
}

uint32_t frameLatestSeq()
{
    portENTER_CRITICAL(&s_mux);
    const uint32_t seq = s_seq;
    portEXIT_CRITICAL(&s_mux);
    return seq;
}

bool frameWait(uint32_t after_seq, uint32_t timeout_ms, Frame &f)
{
    const uint32_t start = millis();
    for (;;) {
        portENTER_CRITICAL(&s_mux);
        const bool fresh = s_latest >= 0 && s_slot[s_latest].seq != after_seq;
        if (fresh) {
            Slot &s = s_slot[s_latest];
            s.readers++;
            f = Frame{ s.buf, s.len, s.seq, s.ts_us, s_latest };
        }
        portEXIT_CRITICAL(&s_mux);
        if (fresh) {
            return true;
        }
        if (millis() - start >= timeout_ms) {
            f.slot = -1;
            return false;
        }
        delay(kPollMs);
    }
}

void frameRelease(Frame &f)
{
    if (f.slot < 0) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    s_slot[f.slot].readers--;
    portEXIT_CRITICAL(&s_mux);
    f.slot = -1;
}
