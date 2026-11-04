/*
 * arducam_mini_2mp_plus.c - ArduCAM Mini 2MP Plus: an OV2640 behind an
 * ArduChip FIFO controller. Implements camera_driver_arducam_mini_2mp_plus.
 *
 *   SPI  ArduChip: test register, capture control, FIFO length and burst
 *        read (arducam_spi.c). Register map: see THIRD_PARTY.md.
 *   I2C  OV2640 over SCCB at 7-bit 0x30 on the board's shared bus, set up
 *        with esp32-camera's OV2640 tables (Apache-2.0), vendored unmodified
 *        in third_party/esp32-camera/.
 *
 * Written for this project; nothing here has run on hardware. esp32-camera's
 * tables are proven on ESP32 boards that wire the OV2640 straight to the
 * chip, not behind an ArduChip. That pairing is the first suspect if frames
 * come out wrong (see docs/hardware-camera.md).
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
#include "sdkconfig.h"

/* Included last: it defines short macro names (RESET, TEST, QS, ...). */
#include "third_party/esp32-camera/ov2640_settings.h"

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

/* OV2640 */
#define SCCB_ADDR            0x30
#define SCCB_TIMEOUT_MS      100
#define OV2640_PID_EXPECTED  0x26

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

/* Register 0xFF selects the bank (BANK_DSP = 0, BANK_SENSOR = 1). */
static esp_err_t ov2640_write(uint8_t bank, uint8_t reg, uint8_t val)
{
    esp_err_t err = sccb_write(BANK_SEL, bank);
    return (err == ESP_OK) ? sccb_write(reg, val) : err;
}

static esp_err_t ov2640_read(uint8_t bank, uint8_t reg, uint8_t *val)
{
    esp_err_t err = sccb_write(BANK_SEL, bank);
    return (err == ESP_OK) ? sccb_read(reg, val) : err;
}

/* Write a {reg, value} table ending in {0, 0}, as esp32-camera's are. Bank
 * switches are ordinary entries for register 0xFF. */
static esp_err_t ov2640_write_table(const uint8_t (*regs)[2])
{
    for (size_t i = 0; regs[i][0] != 0; i++) {
        esp_err_t err = sccb_write(regs[i][0], regs[i][1]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SCCB write 0x%02x = 0x%02x failed: %s", regs[i][0], regs[i][1],
                     esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}

/* ---- OV2640 setup -------------------------------------------------------- */

static esp_err_t ov2640_set_jpeg(void)
{
    esp_err_t err = ov2640_write_table(ov2640_settings_jpeg3);
    /*
     * The one deliberate deviation from esp32-camera: IMAGE_MODE without
     * IMAGE_MODE_HREF_VSYNC. esp32-camera's ESP32 capture path wants HREF
     * held for the whole frame. The ArduChip latches bytes into its FIFO
     * while HREF is high (our reading of Arducam's docs), so HREF = VSYNC
     * would also store the blanking between lines; ArduCAM's own OV2640 JPEG
     * setup leaves HREF as the sensor drives it. Unverified on hardware; if
     * frames are corrupt, removing these three writes is the first test.
     */
    if (err == ESP_OK) {
        err = ov2640_write(BANK_DSP, RESET, RESET_JPEG | RESET_DVP);
    }
    if (err == ESP_OK) {
        err = sccb_write(IMAGE_MODE, IMAGE_MODE_JPEG_EN);
    }
    if (err == ESP_OK) {
        err = sccb_write(RESET, 0x00);
    }
    delay_ms(10);
    return err;
}

/*
 * Frame size. The window arithmetic follows esp32-camera's set_framesize()
 * and set_window() (sensors/ov2640.c, MIT, OpenMV), specialised to our four
 * 4:3 sizes, which use the full 1600x1200 array with zero offset
 * (esp32-camera's ratio_table[0]).
 */
static esp_err_t ov2640_set_framesize(camera_framesize_t fs)
{
    uint16_t max_x = 1600;
    uint16_t max_y = 1200;
    const uint8_t (*mode_regs)[2];
    uint8_t pclk_div = 8; /* esp32-camera's JPEG PCLK divider ... */

    switch (fs) {
    case CAMERA_FS_QVGA: /* sensor in CIF mode */
        mode_regs = ov2640_settings_to_cif;
        max_x /= 4;
        max_y /= 4;
        if (max_y > 296) {
            max_y = 296;
        }
        break;
    case CAMERA_FS_VGA: /* sensor in SVGA mode, DSP scales down */
    case CAMERA_FS_SVGA:
        mode_regs = ov2640_settings_to_svga;
        max_x /= 2;
        max_y /= 2;
        break;
    case CAMERA_FS_UXGA: /* sensor in UXGA mode */
        mode_regs = ov2640_settings_to_uxga;
        pclk_div = 12; /* ... and at UXGA */
        break;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* Window and output-size registers count in units of 4 pixels. */
    const uint16_t wx = max_x / 4;
    const uint16_t wy = max_y / 4;
    const uint16_t ow = camera_framesize_width(fs) / 4;
    const uint16_t oh = camera_framesize_height(fs) / 4;
    const uint8_t win[][2] = {
        { BANK_SEL, BANK_DSP },
        { HSIZE, wx & 0xFF },
        { VSIZE, wy & 0xFF },
        { XOFFL, 0x00 },
        { YOFFL, 0x00 },
        { VHYX, ((wy >> 1) & 0x80) | ((wx >> 5) & 0x08) },
        { TEST, (wx >> 2) & 0x80 },
        { ZMOW, ow & 0xFF },
        { ZMOH, oh & 0xFF },
        { ZMHH, ((oh >> 6) & 0x04) | ((ow >> 8) & 0x03) },
        { 0, 0 },
    };

    esp_err_t err = ov2640_write(BANK_DSP, R_BYPASS, R_BYPASS_DSP_BYPAS);
    if (err == ESP_OK) {
        err = ov2640_write_table(mode_regs);
    }
    if (err == ESP_OK) {
        err = ov2640_write_table(win);
    }
    /* Clocks as esp32-camera sets them for JPEG: CLKRC 0 (no divider, no
     * doubler), R_DVP_SP = manual PCLK divider. */
    if (err == ESP_OK) {
        err = ov2640_write(BANK_SENSOR, CLKRC, 0x00);
    }
    if (err == ESP_OK) {
        err = ov2640_write(BANK_DSP, R_DVP_SP, pclk_div);
    }
    if (err == ESP_OK) {
        err = ov2640_write(BANK_DSP, R_BYPASS, R_BYPASS_DSP_EN);
    }
    delay_ms(10);
    /* esp32-camera re-applies the format after every size change. */
    if (err == ESP_OK) {
        err = ov2640_set_jpeg();
    }
    return err;
}

/*
 * camera_quality_t onto the DSP's QS register (JPEG quantiser scale, 0..63,
 * lower = better and bigger). esp32-camera's examples default to 12. The
 * other two values are starting points, not measured.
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
    err = ov2640_read(BANK_SENSOR, REG_PID, &pid);
    if (err == ESP_OK) {
        err = ov2640_read(BANK_SENSOR, REG_VER, &ver);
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

static esp_err_t ov2640_configure(const camera_config_t *cfg)
{
    /* Soft reset, then esp32-camera's JPEG order: base table, format, size,
     * quality. esp32-camera waits 10 ms after the reset; this runs once at
     * boot, so we allow more. */
    esp_err_t err = ov2640_write(BANK_SENSOR, COM7, COM7_SRST);
    if (err != ESP_OK) {
        return err;
    }
    delay_ms(100);
    err = ov2640_write_table(ov2640_settings_cif);
    if (err == ESP_OK) {
        err = ov2640_set_jpeg();
    }
    if (err == ESP_OK) {
        err = ov2640_set_framesize(cfg->framesize);
    }
    if (err == ESP_OK) {
        err = ov2640_write(BANK_DSP, QS, quality_to_qs(cfg->quality));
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
