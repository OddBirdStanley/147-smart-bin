/*
 * testpattern.cpp - the camera of the testpattern env (camera.h): cycles
 * through the ten embedded 320x240 JPEGs in testpattern/ at about 10 fps, so
 * WiFi, streaming and the viewer can be checked with no camera attached.
 */
#include "config.h"

#if SMARTBIN_TESTPATTERN

#include <Arduino.h>
#include <string.h>

#include "camera.h"

const char *const kCameraModel = "Test pattern";

/* Symbols that board_build.embed_files makes for testpattern/frame_NN.jpg. */
#define FRAME(n)                                                                      \
    extern const uint8_t frame##n##_start[] asm("_binary_testpattern_frame_" #n "_jpg_start"); \
    extern const uint8_t frame##n##_end[] asm("_binary_testpattern_frame_" #n "_jpg_end");
FRAME(01) FRAME(02) FRAME(03) FRAME(04) FRAME(05) FRAME(06) FRAME(07) FRAME(08) FRAME(09) FRAME(10)
#undef FRAME

#define FRAME(n) { frame##n##_start, frame##n##_end }
static const struct {
    const uint8_t *start;
    const uint8_t *end;
} kFrames[] = {
    FRAME(01), FRAME(02), FRAME(03), FRAME(04), FRAME(05),
    FRAME(06), FRAME(07), FRAME(08), FRAME(09), FRAME(10),
};
#undef FRAME

constexpr size_t kCount = sizeof(kFrames) / sizeof(kFrames[0]);
constexpr uint32_t kPeriodMs = 100;

esp_err_t cameraInit()
{
    size_t total = 0;
    for (const auto &f : kFrames) {
        total += (size_t)(f.end - f.start);
    }
    Serial.printf("testpattern: %u embedded frames, %u bytes, about %u fps\n", (unsigned)kCount,
                  (unsigned)total, (unsigned)(1000 / kPeriodMs));
    return ESP_OK;
}

esp_err_t cameraCapture(uint8_t *buf, size_t cap, size_t *len)
{
    static size_t next;
    static uint32_t last;

    /* Pace from the previous capture, restarting from now so a stall never
     * causes a burst. */
    const uint32_t elapsed = millis() - last;
    if (elapsed < kPeriodMs) {
        delay(kPeriodMs - elapsed);
    }
    last = millis();

    const size_t size = (size_t)(kFrames[next].end - kFrames[next].start);
    const uint8_t *data = kFrames[next].start;
    next = (next + 1) % kCount;
    *len = 0;
    if (size > cap) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(buf, data, size);
    *len = size;
    return ESP_OK;
}

#endif /* SMARTBIN_TESTPATTERN */
