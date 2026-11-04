/*
 * arducam_mega.c - Arducam Mega 3MP / 5MP (SPI only). Implements
 * camera_driver_arducam_mega.
 *
 * The Mega's own controller runs the sensor; the host only talks SPI. The
 * register addresses, bit masks, sensor IDs and resolution codes below come
 * from Arducam's MIT-licensed Mega SDK (ArduCAM/Arducam_Mega,
 * src/Arducam/ArducamCamera.c and .h; see THIRD_PARTY.md):
 *   Copyright 2021 Arducam Technology co., Ltd. All Rights Reserved.
 *   This work is licensed under the MIT license, see
 *   third_party/arducam-mega/LICENSE.
 * The code is written for this project and follows the SDK's sequence
 * (reset, detect, format, resolution, quality, capture, burst read).
 * Nothing here has run on hardware.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "arducam_spi.h"
#include "camera.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "arducam_mega";

/* Registers (SDK names in comments). */
#define MEGA_REG_FIFO_CTRL      0x04 /* ARDUCHIP_FIFO */
#define MEGA_FIFO_CLEAR         0x01 /* FIFO_CLEAR_ID_MASK: clear capture-done */
#define MEGA_FIFO_START         0x02 /* FIFO_START_MASK */
#define MEGA_REG_SENSOR_RESET   0x07 /* CAM_REG_SENSOR_RESET */
#define MEGA_SENSOR_RESET       0x40 /* CAM_SENSOR_RESET_ENABLE */
#define MEGA_REG_DEBUG_DEV_ADDR 0x0A /* CAM_REG_DEBUG_DEVICE_ADDRESS */
#define MEGA_SENSOR_I2C_ADDR    0x78 /* CameraInfo.deviceAddress, the same for all */
#define MEGA_REG_FORMAT         0x20 /* CAM_REG_FORMAT */
#define MEGA_FORMAT_JPEG        0x01 /* CAM_IMAGE_PIX_FMT_JPG */
#define MEGA_REG_RESOLUTION     0x21 /* CAM_REG_CAPTURE_RESOLUTION */
#define MEGA_RES_CAPTURE_MODE   0x00 /* CAM_SET_CAPTURE_MODE; 0x80 is video mode */
#define MEGA_REG_QUALITY        0x2A /* CAM_REG_IMAGE_QUALITY */
#define MEGA_REG_SENSOR_ID      0x40 /* CAM_REG_SENSOR_ID */
#define MEGA_REG_YEAR           0x41 /* CAM_REG_YEAR_ID */
#define MEGA_REG_MONTH          0x42 /* CAM_REG_MONTH_ID */
#define MEGA_REG_DAY            0x43 /* CAM_REG_DAY_ID */
#define MEGA_REG_STATE          0x44 /* CAM_REG_SENSOR_STATE, also ARDUCHIP_TRIG */
#define MEGA_STATE_I2C_MASK     0x03
#define MEGA_STATE_I2C_IDLE     0x02 /* CAM_REG_SENSOR_STATE_IDLE */
#define MEGA_STATE_CAP_DONE     0x04 /* CAP_DONE_MASK */
#define MEGA_REG_FIFO_SIZE1     0x45 /* bits 7:0 */
#define MEGA_REG_FIFO_SIZE2     0x46 /* bits 15:8 */
#define MEGA_REG_FIFO_SIZE3     0x47 /* bits 23:16 */
#define MEGA_REG_FPGA_VERSION   0x49 /* CAM_REG_FPGA_VERSION_NUMBER */

/* Estimates, not measured: the SDK waits on these flags without a limit. */
#define MEGA_IDLE_TIMEOUT_MS    500
#define MEGA_DETECT_ATTEMPTS    3

typedef struct {
    uint8_t id;
    const char *model;
    /* Sensors below 0x85 use the SDK's "legacy" resolution codes and have no
     * 800x600 mode (SDK: legacyMode(), CameraInfo_*_legacy). */
    bool legacy;
} mega_sensor_t;

static const mega_sensor_t k_sensors[] = {
    { 0x81, "5MP", true },  /* SENSOR_5MP_1 */
    { 0x82, "3MP", true },  /* SENSOR_3MP_1 */
    { 0x83, "5MP", true },  /* SENSOR_5MP_2 */
    { 0x84, "3MP", true },  /* SENSOR_3MP_2 */
    { 0x85, "5MP", false }, /* SENSOR_5MP */
    { 0x86, "3MP", false }, /* SENSOR_3MP */
    { 0x87, "2MP", false }, /* SENSOR_2MP; not a module we planned for, accepted anyway */
};

static const mega_sensor_t *s_sensor;
static bool s_spi_owned;
static bool s_ready;
/* camera_driver_t.name points here; filled in once the sensor is known. */
static char s_name[48] = "Arducam Mega (not detected yet)";

static void delay_ms(uint32_t ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t ? t : 1);
}

static esp_err_t wait_idle(void)
{
    return arducam_spi_wait_reg(MEGA_REG_STATE, MEGA_STATE_I2C_MASK, MEGA_STATE_I2C_IDLE,
                                MEGA_IDLE_TIMEOUT_MS);
}

/* A settings write: the Mega forwards it to its sensor over its own I2C, and
 * the SDK waits for that to finish after every one. */
static esp_err_t mega_set(uint8_t reg, uint8_t val)
{
    esp_err_t err = arducam_spi_write_reg(reg, val);
    if (err == ESP_OK) {
        err = wait_idle();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "setting reg 0x%02x = 0x%02x failed: %s", reg, val, esp_err_to_name(err));
    }
    return err;
}

/*
 * Our sizes onto the Mega's CAM_IMAGE_MODE codes. New sensors: QVGA 0x03,
 * VGA 0x05, SVGA 0x06, UXGA 0x0A. Legacy sensors, after the SDK's
 * legacyMode(): QVGA 0x01, VGA 0x02, UXGA 0x06, and no SVGA (the SDK would
 * send 0x06 unchanged, which a legacy sensor reads as UXGA).
 */
static esp_err_t mode_code(const mega_sensor_t *s, camera_framesize_t fs, uint8_t *code)
{
    switch (fs) {
    case CAMERA_FS_QVGA:
        *code = s->legacy ? 0x01 : 0x03;
        return ESP_OK;
    case CAMERA_FS_VGA:
        *code = s->legacy ? 0x02 : 0x05;
        return ESP_OK;
    case CAMERA_FS_SVGA:
        if (s->legacy) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        *code = 0x06;
        return ESP_OK;
    case CAMERA_FS_UXGA:
        *code = s->legacy ? 0x06 : 0x0A;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

/* The SDK's IMAGE_QUALITY: HIGH_QUALITY 0, DEFAULT_QUALITY 1, LOW_QUALITY 2. */
static uint8_t quality_code(camera_quality_t q)
{
    switch (q) {
    case CAMERA_QUALITY_HIGH:
        return 0;
    case CAMERA_QUALITY_LOW:
        return 2;
    case CAMERA_QUALITY_DEFAULT:
    default:
        return 1;
    }
}

static const mega_sensor_t *lookup_sensor(uint8_t id)
{
    for (size_t i = 0; i < sizeof(k_sensors) / sizeof(k_sensors[0]); i++) {
        if (k_sensors[i].id == id) {
            return &k_sensors[i];
        }
    }
    return NULL;
}

static esp_err_t reset_and_detect(void)
{
    uint8_t id = 0;
    const mega_sensor_t *found = NULL;
    bool idle_seen = false;

    /* Retried because the module may still be starting when we boot; the
     * SDK has no such loop. Worst case about 1.7 s when nothing is there. */
    for (int attempt = 0; attempt < MEGA_DETECT_ATTEMPTS && found == NULL; attempt++) {
        if (attempt > 0) {
            delay_ms(100);
        }
        esp_err_t err = arducam_spi_write_reg(MEGA_REG_SENSOR_RESET, MEGA_SENSOR_RESET);
        if (err != ESP_OK) {
            return err;
        }
        err = wait_idle();
        if (err == ESP_ERR_TIMEOUT) {
            continue;
        }
        if (err != ESP_OK) {
            return err;
        }
        idle_seen = true;
        err = arducam_spi_read_reg(MEGA_REG_SENSOR_ID, &id);
        if (err != ESP_OK) {
            return err;
        }
        found = lookup_sensor(id);
    }
    if (found == NULL) {
        if (idle_seen) {
            ESP_LOGE(TAG, "unknown sensor id 0x%02x (known: 0x81-0x87)", id);
        } else {
            ESP_LOGE(TAG, "no Arducam Mega on SPI (idle flag never set). Check CS (GPIO %d), "
                     "SCLK/MISO/MOSI wiring and power.", CONFIG_SMARTBIN_PIN_CAM_CS);
        }
        return ESP_ERR_NOT_FOUND;
    }

    /* Firmware date and FPGA version, for the log only. */
    uint8_t year = 0;
    uint8_t month = 0;
    uint8_t day = 0;
    uint8_t fpga = 0;
    esp_err_t err = wait_idle();
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(MEGA_REG_YEAR, &year);
    }
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(MEGA_REG_MONTH, &month);
    }
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(MEGA_REG_DAY, &day);
    }
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(MEGA_REG_FPGA_VERSION, &fpga);
    }
    if (err != ESP_OK) {
        return err;
    }

    s_sensor = found;
    snprintf(s_name, sizeof(s_name), "Arducam Mega %s (sensor id 0x%02x)", found->model, id);
    ESP_LOGI(TAG, "%s%s, firmware 20%02u-%02u-%02u, FPGA version 0x%02x", s_name,
             found->legacy ? ", legacy modes" : "", (unsigned)(year & 0x3F),
             (unsigned)(month & 0x0F), (unsigned)(day & 0x1F), fpga);
    return ESP_OK;
}

static void mega_deinit(void)
{
    s_ready = false;
    if (s_spi_owned) {
        arducam_spi_detach();
        s_spi_owned = false;
    }
}

static esp_err_t mega_init(const camera_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ready || s_spi_owned) {
        return ESP_ERR_INVALID_STATE;
    }

    static const arducam_spi_proto_t proto = {
        .tag = "arducam_mega",
        .read_dummy = 1,  /* register read: addr, dummy, value */
        .burst_dummy = 1, /* burst: 0x3C, dummy, data */
    };
    esp_err_t err = arducam_spi_attach(&proto);
    if (err != ESP_OK) {
        return err;
    }
    s_spi_owned = true;

    uint8_t code = 0;
    err = reset_and_detect();
    if (err == ESP_OK) {
        err = mode_code(s_sensor, cfg->framesize, &code);
        if (err == ESP_ERR_NOT_SUPPORTED) {
            ESP_LOGE(TAG, "%ux%u is not offered by %s%s", camera_framesize_width(cfg->framesize),
                     camera_framesize_height(cfg->framesize), s_name,
                     s_sensor->legacy ? " (legacy firmware has no 800x600)" : "");
        }
    }
    /* Same order as the SDK's begin() and takePicture(). */
    if (err == ESP_OK) {
        err = mega_set(MEGA_REG_DEBUG_DEV_ADDR, MEGA_SENSOR_I2C_ADDR);
    }
    if (err == ESP_OK) {
        err = mega_set(MEGA_REG_FORMAT, MEGA_FORMAT_JPEG);
    }
    if (err == ESP_OK) {
        err = mega_set(MEGA_REG_RESOLUTION, MEGA_RES_CAPTURE_MODE | code);
    }
    if (err == ESP_OK) {
        err = mega_set(MEGA_REG_QUALITY, quality_code(cfg->quality));
    }
    if (err != ESP_OK) {
        mega_deinit();
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "ready: %ux%u JPEG (mode 0x%02x), quality code %u",
             camera_framesize_width(cfg->framesize), camera_framesize_height(cfg->framesize),
             code, quality_code(cfg->quality));
    return ESP_OK;
}

static esp_err_t mega_capture(uint8_t *buf, size_t cap, size_t *len)
{
    if (buf == NULL || len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *len = 0;
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    /* SDK setCapture(): clear the done flag, start, poll for done. The SDK's
     * separate FIFO flush is commented out upstream, so we skip it too. */
    esp_err_t err = arducam_spi_write_reg(MEGA_REG_FIFO_CTRL, MEGA_FIFO_CLEAR);
    if (err == ESP_OK) {
        err = arducam_spi_write_reg(MEGA_REG_FIFO_CTRL, MEGA_FIFO_START);
    }
    if (err != ESP_OK) {
        return err;
    }
    err = arducam_spi_wait_reg(MEGA_REG_STATE, MEGA_STATE_CAP_DONE, MEGA_STATE_CAP_DONE,
                               CONFIG_SMARTBIN_ARDUCAM_CAPTURE_TIMEOUT_MS);
    if (err == ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "capture not done after %d ms", CONFIG_SMARTBIN_ARDUCAM_CAPTURE_TIMEOUT_MS);
        return ESP_ERR_TIMEOUT;
    }
    if (err != ESP_OK) {
        return err;
    }

    uint8_t l1 = 0;
    uint8_t l2 = 0;
    uint8_t l3 = 0;
    err = arducam_spi_read_reg(MEGA_REG_FIFO_SIZE1, &l1);
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(MEGA_REG_FIFO_SIZE2, &l2);
    }
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(MEGA_REG_FIFO_SIZE3, &l3);
    }
    if (err != ESP_OK) {
        return err;
    }
    const uint32_t fifo_len = ((uint32_t)l3 << 16) | ((uint32_t)l2 << 8) | l1;
    if (fifo_len == 0 || fifo_len == 0xFFFFFFu) {
        ESP_LOGW(TAG, "implausible FIFO length %u", (unsigned)fifo_len);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return arducam_spi_read_jpeg(fifo_len, buf, cap, len);
}

const camera_driver_t camera_driver_arducam_mega = {
    .name = s_name,
    .init = mega_init,
    .capture = mega_capture,
    .deinit = mega_deinit,
};
