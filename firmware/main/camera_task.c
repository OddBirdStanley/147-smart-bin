/*
 * camera_task.c - see camera_task.h.
 */
#include "camera_task.h"

#include "camera.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fps_meter.h"
#include "frame_broker.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mjpeg_fmt.h"
#include "sdkconfig.h"

static const char *TAG = "camera";

#define CAMERA_RETRY_MS 5000        /* init retry interval */
#define CAMERA_FAIL_LIMIT 5         /* consecutive failed captures -> error state */
#define CAMERA_FAIL_BACKOFF_MS 20
#define CAMERA_FPS_WINDOW_US (3 * 1000 * 1000)
#define CAMERA_TASK_STACK 4096
#define CAMERA_TASK_PRIO 5

/* Build-time camera choice (Kconfig SMARTBIN_CAMERA_MODEL). */
#if CONFIG_SMARTBIN_CAMERA_TESTPATTERN
static const camera_driver_t *const s_drv = &camera_driver_testpattern;
#define CAMERA_FIXED_QVGA 1
#elif CONFIG_SMARTBIN_CAMERA_ARDUCAM_MINI_2MP_PLUS
static const camera_driver_t *const s_drv = &camera_driver_arducam_mini_2mp_plus;
#define CAMERA_FIXED_QVGA 0
#else
#error "No camera model selected (Kconfig SMARTBIN_CAMERA_MODEL)"
#endif

#if CONFIG_SMARTBIN_CAMERA_FS_VGA
#define CAMERA_CFG_FRAMESIZE CAMERA_FS_VGA
#elif CONFIG_SMARTBIN_CAMERA_FS_SVGA
#define CAMERA_CFG_FRAMESIZE CAMERA_FS_SVGA
#elif CONFIG_SMARTBIN_CAMERA_FS_UXGA
#define CAMERA_CFG_FRAMESIZE CAMERA_FS_UXGA
#else
#define CAMERA_CFG_FRAMESIZE CAMERA_FS_QVGA
#endif

#if CONFIG_SMARTBIN_CAMERA_QUALITY_HIGH
#define CAMERA_CFG_QUALITY CAMERA_QUALITY_HIGH
#elif CONFIG_SMARTBIN_CAMERA_QUALITY_LOW
#define CAMERA_CFG_QUALITY CAMERA_QUALITY_LOW
#else
#define CAMERA_CFG_QUALITY CAMERA_QUALITY_DEFAULT
#endif

typedef enum {
    CAM_STARTING,
    CAM_RUNNING,
    CAM_ERROR,
} cam_state_t;

static SemaphoreHandle_t s_lock;
static cam_state_t s_state = CAM_STARTING;
static const char *s_error = "starting";
static uint32_t s_frames;
static uint32_t s_dropped;
static uint32_t s_last_bytes;
static fps_meter_t s_fps;

static void set_state(cam_state_t st, esp_err_t err)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state = st;
    s_error = (st == CAM_RUNNING) ? NULL : esp_err_to_name(err);
    xSemaphoreGive(s_lock);
}

static void record_frame(size_t len, int64_t ts_us)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_frames++;
    s_last_bytes = (uint32_t)len;
    fps_meter_add(&s_fps, ts_us);
    s_state = CAM_RUNNING;
    s_error = NULL;
    xSemaphoreGive(s_lock);
}

static void record_drop(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_dropped++;
    xSemaphoreGive(s_lock);
}

static void camera_task(void *arg)
{
    (void)arg;
    const camera_config_t cfg = {
        .framesize = CAMERA_CFG_FRAMESIZE,
        .quality = CAMERA_CFG_QUALITY,
    };
    bool ready = false;
    unsigned fails = 0;
    esp_err_t last_logged = ESP_OK;

    for (;;) {
        if (!ready) {
            esp_err_t err = s_drv->init(&cfg);
            if (err != ESP_OK) {
                if (err != last_logged) {
                    ESP_LOGE(TAG, "%s: init failed: %s; retrying every %d s",
                             s_drv->name, esp_err_to_name(err), CAMERA_RETRY_MS / 1000);
                    last_logged = err;
                }
                set_state(CAM_ERROR, err);
                if (s_drv->deinit != NULL) {
                    s_drv->deinit();
                }
                vTaskDelay(pdMS_TO_TICKS(CAMERA_RETRY_MS));
                continue;
            }
            /* The name is read after init: camera.h lets a driver refine it
             * there. The stack figure is the low-water mark so far, which
             * includes the driver's init path. */
            ESP_LOGI(TAG, "%s ready (camera task stack: %u of %d bytes never used)", s_drv->name,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL), CAMERA_TASK_STACK);
            ready = true;
            fails = 0;
            last_logged = ESP_OK;
            set_state(CAM_RUNNING, ESP_OK);
        }

        size_t cap = 0;
        uint8_t *buf = frame_broker_begin_write(&cap);
        size_t len = 0;
        esp_err_t err = s_drv->capture(buf, cap, &len);
        int64_t ts = esp_timer_get_time();
        if (err == ESP_OK && (len > cap || !jpeg_looks_complete(buf, len))) {
            err = ESP_ERR_INVALID_RESPONSE; /* driver returned something that is not a JPEG */
        }
        if (err == ESP_OK) {
            frame_broker_commit(len, ts);
            record_frame(len, ts);
            if (fails >= CAMERA_FAIL_LIMIT) {
                ESP_LOGI(TAG, "capturing again");
            }
            fails = 0;
            continue;
        }

        record_drop();
        fails++;
        if (fails == 1 || fails == CAMERA_FAIL_LIMIT) {
            ESP_LOGW(TAG, "capture failed: %s (%u in a row)", esp_err_to_name(err), fails);
        }
        if (fails < CAMERA_FAIL_LIMIT) {
            vTaskDelay(pdMS_TO_TICKS(CAMERA_FAIL_BACKOFF_MS));
            continue;
        }
        set_state(CAM_ERROR, err);
        if (err == ESP_ERR_INVALID_SIZE) {
            /* The camera works but frames do not fit: re-init would not help. */
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        ESP_LOGE(TAG, "%s: %u failed captures, re-initialising in %d s",
                 s_drv->name, fails, CAMERA_RETRY_MS / 1000);
        if (s_drv->deinit != NULL) {
            s_drv->deinit();
        }
        ready = false;
        vTaskDelay(pdMS_TO_TICKS(CAMERA_RETRY_MS));
    }
}

esp_err_t camera_task_start(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
        fps_meter_reset(&s_fps);
    }
    esp_err_t err = frame_broker_init(CONFIG_SMARTBIN_CAMERA_FRAME_BUF_SIZE);
    if (err != ESP_OK) {
        set_state(CAM_ERROR, err);
        return err;
    }
    if (xTaskCreate(camera_task, "camera", CAMERA_TASK_STACK, NULL, CAMERA_TASK_PRIO, NULL) != pdPASS) {
        set_state(CAM_ERROR, ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void camera_get_status(camera_status_t *out)
{
    out->model = s_drv->name;
#if CAMERA_FIXED_QVGA
    out->width = 320;
    out->height = 240;
#else
    out->width = camera_framesize_width(CAMERA_CFG_FRAMESIZE);
    out->height = camera_framesize_height(CAMERA_CFG_FRAMESIZE);
#endif
    out->frame_buf_size = frame_broker_buf_size();
    out->frame_buf_psram = frame_broker_in_psram();
    if (s_lock == NULL) {
        out->ok = false;
        out->error = "starting";
        out->fps_x10 = 0;
        out->frames = out->dropped = out->last_frame_bytes = 0;
        return;
    }
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->ok = (s_state == CAM_RUNNING);
    out->error = s_error;
    out->frames = s_frames;
    out->dropped = s_dropped;
    out->last_frame_bytes = s_last_bytes;
    out->fps_x10 = fps_meter_x10(&s_fps, now, CAMERA_FPS_WINDOW_US);
    xSemaphoreGive(s_lock);
}

bool camera_in_error(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool err = (s_state == CAM_ERROR);
    xSemaphoreGive(s_lock);
    return err;
}
