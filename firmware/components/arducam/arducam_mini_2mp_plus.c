/*
 * arducam_mini_2mp_plus.c - ArduCAM Mini 2MP Plus: an OV2640 behind an
 * ArduChip FIFO controller. Implements camera_driver_arducam_mini_2mp_plus.
 *
 *   SPI  ArduChip: test register, capture control, FIFO length and burst
 *        read (arducam_spi.c). Register map: see THIRD_PARTY.md.
 *   I2C  OV2640 over SCCB at 7-bit 0x30 on the board's shared bus, set up
 *        with Arducam's own OV2640 tables for this module (PICO_SPI_CAM,
 *        0BSD-style licence, vendored unmodified in
 *        third_party/arducam-pico-spi-cam/; owner approval Q12, 2026-11-04).
 *
 * Written for this project; nothing here has run on hardware. The register
 * sequence replays what Arducam's libraries send to this module (InitCAM()
 * then OV2640_set_JPEG_size()), see ov2640_configure().
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arducam_spi.h"
#include "board.h"
#include "camera.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ov2640_tables.h"
#include "sdkconfig.h"

static const char *TAG = "arducam_mini";

/* ArduChip registers on the Mini 2MP Plus. */
#define CHIP_REG_TEST        0x00
#define CHIP_REG_FIFO_CTRL   0x04
#define CHIP_FIFO_CLEAR      0x01 /* clear the capture-done flag */
#define CHIP_FIFO_START      0x02 /* start one capture */
#define CHIP_REG_RESET       0x07
#define CHIP_RESET_ASSERT    0x80
#define CHIP_REG_TRIG        0x41
#define CHIP_TRIG_CAP_DONE   0x08
#define CHIP_REG_FIFO_SIZE1  0x42 /* bits 7:0 */
#define CHIP_REG_FIFO_SIZE2  0x43 /* bits 15:8 */
#define CHIP_REG_FIFO_SIZE3  0x44 /* bits 22:16 in its bits 6:0 */
#define CHIP_FIFO_LEN_MASK   0x7FFFFFu
#define CHIP_FIFO_MAX        0x7FFFFFu /* 8 MiB frame buffer; a full count is garbage */

/* OV2640 (register numbers from the OV2640 datasheet; the same values are
 * in Arducam's code). Register 0xFF selects the bank for all others. */
#define SCCB_ADDR            0x30
#define SCCB_TIMEOUT_MS      100
#define OV2640_PID_EXPECTED  0x26
#define OV_BANK_SEL          0xFF
#define OV_BANK_DSP          0x00
#define OV_BANK_SENSOR       0x01
#define OV_SENSOR_COM7       0x12 /* sensor bank */
#define OV_COM7_SRST         0x80 /* soft reset */
#define OV_SENSOR_COM10      0x15 /* sensor bank: VSYNC/HREF/PCLK polarity */
#define OV_SENSOR_PID        0x0A /* sensor bank, product ID high (0x26) */
#define OV_SENSOR_VER        0x0B /* sensor bank, product ID low (0x41 or 0x42) */
#define OV_DSP_QS            0x44 /* DSP bank: JPEG quantiser scale */
/* A table ends with {0xFF, 0xFF}. The longest one used, OV2640_JPEG_INIT,
 * has under 200 entries; the cap only stops a runaway walk. */
#define OV_TABLE_MAX         512
/* Arducam's examples wait 1 s after OV2640_set_JPEG_size() before the first
 * capture, presumably for exposure and white balance to settle. */
#define OV_SETTLE_MS         1000

static i2c_master_dev_handle_t s_sccb;
static bool s_spi_owned;
static bool s_ready;

static void delay_ms(uint32_t ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t ? t : 1);
}

/* ---- SCCB ---------------------------------------------------------------- */

static esp_err_t sccb_write(uint8_t reg, uint8_t val)
{
    const uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_sccb, b, sizeof(b), SCCB_TIMEOUT_MS);
}

static esp_err_t sccb_read(uint8_t reg, uint8_t *val)
{
    esp_err_t err = i2c_master_transmit_receive(s_sccb, &reg, 1, val, 1, SCCB_TIMEOUT_MS);
    if (err == ESP_OK) {
        return ESP_OK;
    }
    /* Real SCCB has no repeated start. If the sensor refused one, retry
     * with a STOP between the address write and the read, which is also
     * what esp32-camera falls back to. */
    err = i2c_master_transmit(s_sccb, &reg, 1, SCCB_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    return i2c_master_receive(s_sccb, val, 1, SCCB_TIMEOUT_MS);
}

/* Register 0xFF selects the bank (OV_BANK_DSP = 0, OV_BANK_SENSOR = 1). */
static esp_err_t ov2640_write(uint8_t bank, uint8_t reg, uint8_t val)
{
    esp_err_t err = sccb_write(OV_BANK_SEL, bank);
    return (err == ESP_OK) ? sccb_write(reg, val) : err;
}

static esp_err_t ov2640_read(uint8_t bank, uint8_t reg, uint8_t *val)
{
    esp_err_t err = sccb_write(OV_BANK_SEL, bank);
    return (err == ESP_OK) ? sccb_read(reg, val) : err;
}

/*
 * Write one Arducam table exactly as Arducam's wrSensorRegs8_8() does: every
 * entry in order, including the closing {0xFF, 0xFF}. That end entry is a
 * bank-select write (0xFF has bit 0 set, so it selects the sensor bank), and
 * it matters for the next table; see ov2640_configure().
 */
static esp_err_t ov2640_write_list(const struct sensor_reg *list, const char *what)
{
    for (size_t i = 0; i < OV_TABLE_MAX; i++) {
        const uint8_t reg = (uint8_t)list[i].reg;
        const uint8_t val = (uint8_t)list[i].val;
        esp_err_t err = sccb_write(reg, val);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s: SCCB write 0x%02x = 0x%02x (entry %u) failed: %s", what, reg, val,
                     (unsigned)i, esp_err_to_name(err));
            return err;
        }
        if (list[i].reg == 0xFF && list[i].val == 0xFF) {
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "%s: no end entry within %d entries", what, OV_TABLE_MAX);
    return ESP_ERR_INVALID_SIZE;
}

/* Arducam's size table for each of our frame sizes. */
static const struct sensor_reg *size_table(camera_framesize_t fs)
{
    switch (fs) {
    case CAMERA_FS_QVGA: return ov2640_tbl_320x240;
    case CAMERA_FS_VGA:  return ov2640_tbl_640x480;
    case CAMERA_FS_SVGA: return ov2640_tbl_800x600;
    case CAMERA_FS_UXGA: return ov2640_tbl_1600x1200;
    }
    return NULL;
}

/*
 * camera_quality_t onto the DSP's QS register (JPEG quantiser scale, 0..63,
 * lower = better and bigger). None of the Arducam tables used here writes
 * QS (DSP 0x44), so without this the sensor would keep its reset value.
 * 12 is esp32-camera's example default; the other two values are starting
 * points, not measured. This QS write is ours, not Arducam's.
 */
static uint8_t quality_to_qs(camera_quality_t q)
{
    switch (q) {
    case CAMERA_QUALITY_HIGH:
        return 8;
    case CAMERA_QUALITY_LOW:
        return 25;
    case CAMERA_QUALITY_DEFAULT:
    default:
        return 12;
    }
}

/* ---- bring-up ------------------------------------------------------------ */

static esp_err_t chip_reset_and_test(void)
{
    /* Reset the ArduChip, as Arducam's Mini 2MP Plus examples do first. */
    esp_err_t err = arducam_spi_write_reg(CHIP_REG_RESET, CHIP_RESET_ASSERT);
    if (err != ESP_OK) {
        return err;
    }
    delay_ms(100);
    err = arducam_spi_write_reg(CHIP_REG_RESET, 0x00);
    if (err != ESP_OK) {
        return err;
    }
    delay_ms(100);

    /* Two patterns, so a MISO stuck at one level cannot pass. */
    static const uint8_t patterns[] = { 0x55, 0xAA };
    uint8_t wrote = 0;
    uint8_t seen = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        bool ok = true;
        for (size_t i = 0; ok && i < sizeof(patterns); i++) {
            wrote = patterns[i];
            err = arducam_spi_write_reg(CHIP_REG_TEST, wrote);
            if (err == ESP_OK) {
                err = arducam_spi_read_reg(CHIP_REG_TEST, &seen);
            }
            if (err != ESP_OK) {
                return err; /* an SPI driver error, not a missing camera */
            }
            ok = (seen == wrote);
        }
        if (ok) {
            return ESP_OK;
        }
        delay_ms(50);
    }
    ESP_LOGE(TAG, "no ArduChip on SPI: test register wrote 0x%02x, read 0x%02x. "
             "Check CS (GPIO %d), SCLK/MISO/MOSI wiring and power.",
             wrote, seen, CONFIG_SMARTBIN_PIN_CAM_CS);
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t ov2640_attach_and_probe(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SCCB_ADDR,
        .scl_speed_hz = CONFIG_SMARTBIN_I2C_FREQ_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_sccb);
    if (err != ESP_OK) {
        s_sccb = NULL;
        ESP_LOGE(TAG, "i2c_master_bus_add_device failed: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t pid = 0;
    uint8_t ver = 0;
    err = ov2640_read(OV_BANK_SENSOR, OV_SENSOR_PID, &pid);
    if (err == ESP_OK) {
        err = ov2640_read(OV_BANK_SENSOR, OV_SENSOR_VER, &ver);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no answer from the OV2640 at I2C 0x%02x (%s). Check SDA (GPIO %d), "
                 "SCL (GPIO %d) and pull-ups.", SCCB_ADDR, esp_err_to_name(err),
                 CONFIG_SMARTBIN_PIN_I2C_SDA, CONFIG_SMARTBIN_PIN_I2C_SCL);
        return ESP_ERR_NOT_FOUND;
    }
    if (pid != OV2640_PID_EXPECTED) {
        ESP_LOGE(TAG, "I2C 0x%02x answered with chip ID 0x%02x 0x%02x, not an OV2640 (0x26)",
                 SCCB_ADDR, pid, ver);
        return ESP_ERR_NOT_FOUND;
    }
    if (ver != 0x41 && ver != 0x42) {
        ESP_LOGW(TAG, "OV2640 version byte 0x%02x is neither 0x41 nor 0x42; carrying on", ver);
    }
    ESP_LOGI(TAG, "OV2640 found (PID 0x%02x, VER 0x%02x)", pid, ver);
    return ESP_OK;
}

/*
 * Arducam's sequence for the Mini 2MP Plus in JPEG mode, as their InitCAM()
 * and OV2640_set_JPEG_size() send it (PICO_SPI_CAM C/ArduCAM/ArduCAM.cpp;
 * the ArduCAM Arduino library does the same), then our QS write.
 *
 * Bank selects, traced through the tables (0xFF = 0 is DSP, 1 is sensor):
 *   - soft reset in the sensor bank, 100 ms;
 *   - OV2640_JPEG_INIT switches banks itself and ends with 0xFF = 0xFF,
 *     which leaves the sensor bank selected;
 *   - OV2640_YUV422 starts with 0xFF = 0x00 and sets, in the DSP bank,
 *     R_BYPASS (0x05) = 0x00 (DSP on) and IMAGE_MODE (0xDA) = 0x10: JPEG
 *     output on, HREF not stretched over VSYNC. That is the JPEG output the
 *     ArduChip FIFO path needs. It ends with 0xFF = 0xFF (sensor bank);
 *   - OV2640_JPEG has no bank select before its first six entries (0xE0,
 *     0xE1, 0xE5, 0xD7, 0xDA, 0xE0, which are DSP register numbers). With
 *     Arducam's writer they land in the sensor bank. We send them the same
 *     way, since that is the sequence Arducam's libraries use with this
 *     module; the DSP values that matter were already set by OV2640_YUV422.
 *     Then 0xFF = 0x01, REG04 = 0x08;
 *   - sensor bank COM10 (0x15) = 0x00, then OV2640_320x240_JPEG;
 *   - the size table for cfg->framesize (each starts with 0xFF = 0x01 and
 *     switches to the DSP bank itself); for 320x240 that is the same table
 *     again, as in Arducam's examples;
 *   - DSP bank QS (ours), then a 1 s settle, as in Arducam's examples.
 * This replaces the esp32-camera tables and L2's IMAGE_MODE rewrite: the
 * rewrite produced IMAGE_MODE = 0x10, which Arducam's YUV422 table already
 * writes. Unverified on hardware.
 */
static esp_err_t ov2640_configure(const camera_config_t *cfg)
{
    const struct sensor_reg *size = size_table(cfg->framesize);
    if (size == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = ov2640_write(OV_BANK_SENSOR, OV_SENSOR_COM7, OV_COM7_SRST);
    if (err != ESP_OK) {
        return err;
    }
    delay_ms(100);
    err = ov2640_write_list(ov2640_tbl_jpeg_init, "OV2640_JPEG_INIT");
    if (err == ESP_OK) {
        err = ov2640_write_list(ov2640_tbl_yuv422, "OV2640_YUV422");
    }
    if (err == ESP_OK) {
        err = ov2640_write_list(ov2640_tbl_jpeg, "OV2640_JPEG");
    }
    if (err == ESP_OK) {
        err = ov2640_write(OV_BANK_SENSOR, OV_SENSOR_COM10, 0x00);
    }
    if (err == ESP_OK) {
        err = ov2640_write_list(ov2640_tbl_320x240, "OV2640_320x240_JPEG");
    }
    if (err == ESP_OK) {
        err = ov2640_write_list(size, "frame size table");
    }
    if (err == ESP_OK) {
        err = ov2640_write(OV_BANK_DSP, OV_DSP_QS, quality_to_qs(cfg->quality));
    }
    if (err == ESP_OK) {
        delay_ms(OV_SETTLE_MS);
    }
    return err;
}

/* ---- camera_driver_t ----------------------------------------------------- */

static void mini_deinit(void)
{
    s_ready = false;
    if (s_sccb != NULL) {
        i2c_master_bus_rm_device(s_sccb);
        s_sccb = NULL;
    }
    if (s_spi_owned) {
        arducam_spi_detach();
        s_spi_owned = false;
    }
}

static esp_err_t mini_init(const camera_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ready || s_spi_owned) {
        return ESP_ERR_INVALID_STATE;
    }
    switch (cfg->framesize) {
    case CAMERA_FS_QVGA:
    case CAMERA_FS_VGA:
    case CAMERA_FS_SVGA:
    case CAMERA_FS_UXGA:
        break; /* the OV2640 does all four */
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "no I2C bus: call board_init() first");
        return ESP_ERR_INVALID_STATE;
    }

    static const arducam_spi_proto_t proto = {
        .tag = "arducam_mini",
        .read_dummy = 0,  /* register read: addr, value */
        .burst_dummy = 0, /* burst: 0x3C, data (a stray leading byte is tolerated) */
    };
    esp_err_t err = arducam_spi_attach(&proto);
    if (err != ESP_OK) {
        return err;
    }
    s_spi_owned = true;

    err = chip_reset_and_test();
    if (err == ESP_OK) {
        err = ov2640_attach_and_probe(bus);
    }
    if (err == ESP_OK) {
        err = ov2640_configure(cfg);
    }
    if (err != ESP_OK) {
        mini_deinit();
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "ready: %ux%u JPEG, QS %u", camera_framesize_width(cfg->framesize),
             camera_framesize_height(cfg->framesize), quality_to_qs(cfg->quality));
    return ESP_OK;
}

static esp_err_t mini_capture(uint8_t *buf, size_t cap, size_t *len)
{
    if (buf == NULL || len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *len = 0;
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Flush/clear: Arducam's flush_fifo() and clear_fifo_flag() are both
     * this one write, so once is enough. Their examples never rewind the
     * FIFO pointers by hand before a capture, so neither do we. */
    esp_err_t err = arducam_spi_write_reg(CHIP_REG_FIFO_CTRL, CHIP_FIFO_CLEAR);
    if (err == ESP_OK) {
        err = arducam_spi_write_reg(CHIP_REG_FIFO_CTRL, CHIP_FIFO_START);
    }
    if (err != ESP_OK) {
        return err;
    }

    err = arducam_spi_wait_reg(CHIP_REG_TRIG, CHIP_TRIG_CAP_DONE, CHIP_TRIG_CAP_DONE,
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
    err = arducam_spi_read_reg(CHIP_REG_FIFO_SIZE1, &l1);
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(CHIP_REG_FIFO_SIZE2, &l2);
    }
    if (err == ESP_OK) {
        err = arducam_spi_read_reg(CHIP_REG_FIFO_SIZE3, &l3);
    }
    if (err != ESP_OK) {
        return err;
    }
    const uint32_t fifo_len =
        (((uint32_t)(l3 & 0x7F) << 16) | ((uint32_t)l2 << 8) | l1) & CHIP_FIFO_LEN_MASK;
    if (fifo_len == 0 || fifo_len >= CHIP_FIFO_MAX) {
        ESP_LOGW(TAG, "implausible FIFO length %u", (unsigned)fifo_len);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return arducam_spi_read_jpeg(fifo_len, buf, cap, len);
}

const camera_driver_t camera_driver_arducam_mini_2mp_plus = {
    .name = "Arducam Mini 2MP Plus (OV2640)",
    .init = mini_init,
    .capture = mini_capture,
    .deinit = mini_deinit,
};
