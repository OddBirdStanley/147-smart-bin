/*
 * frame_broker.c - see frame_broker.h.
 */
#include "frame_broker.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "broker";

#define EV_READER_BITS ((EventBits_t)((1u << FRAME_BROKER_MAX_READERS) - 1u))
#define EV_RELEASED ((EventBits_t)(1u << 23)) /* highest usable event bit */

typedef struct {
    uint8_t *buf;
    size_t len;
    uint32_t seq;
    int64_t ts_us;
    int readers;
} slot_t;

static slot_t s_slot[2];
static size_t s_cap;
static bool s_psram;
static int s_latest = -1; /* slot index of the newest frame, -1 = none */
static int s_write;       /* slot handed out by begin_write() */
static uint32_t s_seq;
static SemaphoreHandle_t s_mutex;
static EventGroupHandle_t s_events;

/*
 * PSRAM only when the build has it (CONFIG_SPIRAM); the owner's board has
 * none, so the normal path is internal RAM. The buffers need no DMA
 * capability: the Arducam driver reads the FIFO through its own small DMA
 * bounce buffer and copies into them.
 */
static uint8_t *alloc_frame_buf(size_t size, bool *in_psram)
{
    *in_psram = false;
#if CONFIG_SPIRAM
    uint8_t *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        *in_psram = true;
        return p;
    }
#endif
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void free_all(void)
{
    for (int i = 0; i < 2; i++) {
        heap_caps_free(s_slot[i].buf);
        s_slot[i].buf = NULL;
    }
    if (s_mutex != NULL) {
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
    }
    if (s_events != NULL) {
        vEventGroupDelete(s_events);
        s_events = NULL;
    }
}

esp_err_t frame_broker_init(size_t buf_size)
{
    if (s_cap != 0) {
        return ESP_OK; /* already set up */
    }
    s_mutex = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();
    if (s_mutex == NULL || s_events == NULL) {
        free_all();
        return ESP_ERR_NO_MEM;
    }
    bool psram[2] = {false, false};
    for (int i = 0; i < 2; i++) {
        s_slot[i].buf = alloc_frame_buf(buf_size, &psram[i]);
        if (s_slot[i].buf == NULL) {
            ESP_LOGE(TAG, "cannot allocate frame buffer %d of %u bytes (largest free internal block %u)",
                     i, (unsigned)buf_size,
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
            free_all();
            return ESP_ERR_NO_MEM;
        }
    }
    s_cap = buf_size;
    s_psram = psram[0] && psram[1];
    ESP_LOGI(TAG, "2 frame buffers of %u bytes in %s", (unsigned)buf_size,
             s_psram ? "PSRAM" : (psram[0] || psram[1]) ? "PSRAM + internal RAM" : "internal RAM");
    return ESP_OK;
}

size_t frame_broker_buf_size(void)
{
    return s_cap;
}

bool frame_broker_in_psram(void)
{
    return s_psram;
}

uint8_t *frame_broker_begin_write(size_t *cap)
{
    for (;;) {
        xEventGroupClearBits(s_events, EV_RELEASED);
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        int w = (s_latest == 0) ? 1 : 0; /* never the published frame */
        bool free_slot = (s_slot[w].readers == 0);
        if (free_slot) {
            s_write = w;
        }
        xSemaphoreGive(s_mutex);
        if (free_slot) {
            *cap = s_cap;
            return s_slot[w].buf;
        }
        /* A reader still sends the older frame; wait for any release. */
        xEventGroupWaitBits(s_events, EV_RELEASED, pdTRUE, pdFALSE, pdMS_TO_TICKS(1000));
    }
}

void frame_broker_commit(size_t len, int64_t ts_us)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    slot_t *s = &s_slot[s_write];
    s_seq++;
    if (s_seq == 0) {
        s_seq = 1; /* 0 means "no frame" to readers */
    }
    s->len = len;
    s->seq = s_seq;
    s->ts_us = ts_us;
    s_latest = s_write;
    xSemaphoreGive(s_mutex);
    xEventGroupSetBits(s_events, EV_READER_BITS);
}

/* Caller holds s_mutex and has checked s_latest >= 0. */
static void take_latest(frame_ref_t *out)
{
    slot_t *s = &s_slot[s_latest];
    s->readers++;
    out->data = s->buf;
    out->len = s->len;
    out->seq = s->seq;
    out->ts_us = s->ts_us;
    out->slot = s_latest;
}

bool frame_broker_get_latest(frame_ref_t *out)
{
    out->slot = -1;
    if (s_mutex == NULL) {
        return false;
    }
    bool ok = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_latest >= 0) {
        take_latest(out);
        ok = true;
    }
    xSemaphoreGive(s_mutex);
    return ok;
}

bool frame_broker_wait_newer(uint32_t after_seq, unsigned reader_id, uint32_t timeout_ms,
                             frame_ref_t *out)
{
    out->slot = -1;
    if (s_mutex == NULL || reader_id >= FRAME_BROKER_MAX_READERS) {
        vTaskDelay(pdMS_TO_TICKS(timeout_ms)); /* never let a caller's retry loop spin */
        return false;
    }
    const EventBits_t bit = (EventBits_t)(1u << reader_id);
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        /* Clear before checking, so a commit in between is not lost. */
        xEventGroupClearBits(s_events, bit);
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        if (s_latest >= 0 && s_slot[s_latest].seq != after_seq) {
            take_latest(out);
            xSemaphoreGive(s_mutex);
            return true;
        }
        xSemaphoreGive(s_mutex);
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= timeout) {
            return false;
        }
        xEventGroupWaitBits(s_events, bit, pdTRUE, pdFALSE, timeout - elapsed);
    }
}

void frame_broker_release(frame_ref_t *ref)
{
    if (ref == NULL || ref->slot < 0 || ref->slot > 1) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_slot[ref->slot].readers > 0) {
        s_slot[ref->slot].readers--;
    }
    xSemaphoreGive(s_mutex);
    ref->slot = -1;
    xEventGroupSetBits(s_events, EV_RELEASED);
}
