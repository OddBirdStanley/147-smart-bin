/*
 * testpattern.c - camera_driver_testpattern: a camera that needs no hardware.
 *
 * It cycles through the ten embedded 320x240 JPEGs (frames/frame_01..10.jpg,
 * EMBED_FILES) and paces capture() to about 10 frames per second, so the
 * whole capture -> broker -> HTTP path runs without a camera attached.
 */
#include <stddef.h>
#include <string.h>

#include "camera.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "testpattern";

#define TESTPATTERN_PERIOD_MS 100 /* about 10 fps */

#define DECLARE_FRAME(n)                                                       \
    extern const uint8_t frame_##n##_start[] asm("_binary_frame_" #n "_jpg_start"); \
    extern const uint8_t frame_##n##_end[] asm("_binary_frame_" #n "_jpg_end")

DECLARE_FRAME(01);
DECLARE_FRAME(02);
DECLARE_FRAME(03);
DECLARE_FRAME(04);
DECLARE_FRAME(05);
DECLARE_FRAME(06);
DECLARE_FRAME(07);
DECLARE_FRAME(08);
DECLARE_FRAME(09);
DECLARE_FRAME(10);

typedef struct {
    const uint8_t *start;
    const uint8_t *end;
} embedded_frame_t;

#define FRAME_ENTRY(n) { frame_##n##_start, frame_##n##_end }

static const embedded_frame_t s_frames[] = {
    FRAME_ENTRY(01), FRAME_ENTRY(02), FRAME_ENTRY(03), FRAME_ENTRY(04), FRAME_ENTRY(05),
    FRAME_ENTRY(06), FRAME_ENTRY(07), FRAME_ENTRY(08), FRAME_ENTRY(09), FRAME_ENTRY(10),
};

#define FRAME_COUNT (sizeof(s_frames) / sizeof(s_frames[0]))

static size_t s_next;
static TickType_t s_last_tick;
static bool s_have_last;

static esp_err_t testpattern_init(const camera_config_t *cfg)
{
    if (cfg != NULL && cfg->framesize != CAMERA_FS_QVGA) {
        ESP_LOGW(TAG, "the test pattern is always 320x240; the configured frame size is ignored");
    }
    s_next = 0;
    s_have_last = false;
    size_t total = 0;
    for (size_t i = 0; i < FRAME_COUNT; i++) {
        total += (size_t)(s_frames[i].end - s_frames[i].start);
    }
    ESP_LOGI(TAG, "%u embedded frames, %u bytes, about %d fps",
             (unsigned)FRAME_COUNT, (unsigned)total, 1000 / TESTPATTERN_PERIOD_MS);
    return ESP_OK;
}

/* Sleep so that consecutive captures are at least one period apart. */
static void pace(void)
{
    TickType_t period = pdMS_TO_TICKS(TESTPATTERN_PERIOD_MS);
    if (period == 0) {
        period = 1;
    }
    if (s_have_last) {
        TickType_t elapsed = xTaskGetTickCount() - s_last_tick;
        if (elapsed < period) {
            vTaskDelay(period - elapsed);
        }
    }
    /* Restart from now (not last + period), so a stall never causes a burst. */
    s_last_tick = xTaskGetTickCount();
    s_have_last = true;
}

static esp_err_t testpattern_capture(uint8_t *buf, size_t cap, size_t *len)
{
    if (buf == NULL || len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    pace();

    const embedded_frame_t *f = &s_frames[s_next];
    s_next = (s_next + 1) % FRAME_COUNT;
    size_t size = (size_t)(f->end - f->start);
    if (size > cap) {
        *len = 0;
        return ESP_ERR_INVALID_SIZE; /* this frame is dropped */
    }
    memcpy(buf, f->start, size);
    *len = size;
    return ESP_OK;
}

const camera_driver_t camera_driver_testpattern = {
    .name = "Test pattern",
    .init = testpattern_init,
    .capture = testpattern_capture,
    .deinit = NULL,
};
