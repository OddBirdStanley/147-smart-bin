/*
 * board.c - the shared I2C master bus and SPI bus (see board.h).
 *
 * Everything comes from the "Smart bin: board wiring" Kconfig menu; no pin
 * or host is hardcoded, so the same code builds for ESP32, ESP32-S3 and
 * ESP32-C3.
 *
 * I2C clock: the new i2c_master driver sets the SCL frequency per device,
 * not per bus. Drivers that add a device to board_i2c_bus() should use
 * CONFIG_SMARTBIN_I2C_FREQ_HZ as i2c_device_config_t.scl_speed_hz.
 */
#include "board.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

static const char *TAG = "board";

/* Kconfig "2 = SPI2, 3 = SPI3" -> spi_host_device_t. */
#if CONFIG_SMARTBIN_SPI_HOST == 2
#define BOARD_SPI_HOST SPI2_HOST
#elif CONFIG_SMARTBIN_SPI_HOST == 3
#if SOC_SPI_PERIPH_NUM > 2
#define BOARD_SPI_HOST SPI3_HOST
#else
#error "CONFIG_SMARTBIN_SPI_HOST is 3, but this chip has no SPI3 (ESP32-C3 has only SPI2). Set it to 2 in menuconfig."
#endif
#else
#error "CONFIG_SMARTBIN_SPI_HOST must be 2 or 3"
#endif

#if defined(SOC_HP_I2C_NUM)
#define BOARD_I2C_PORTS SOC_HP_I2C_NUM
#else
#define BOARD_I2C_PORTS SOC_I2C_NUM
#endif
#if CONFIG_SMARTBIN_I2C_PORT >= BOARD_I2C_PORTS
#error "CONFIG_SMARTBIN_I2C_PORT does not exist on this chip (ESP32-C3 has only port 0). Fix it in menuconfig."
#endif

#if CONFIG_SMARTBIN_I2C_INTERNAL_PULLUPS
#define BOARD_I2C_PULLUPS 1
#else
#define BOARD_I2C_PULLUPS 0
#endif

/* Contract: max_transfer_sz >= 4096, drivers read FIFOs in <= 4096-byte chunks. */
#define BOARD_SPI_MAX_TRANSFER 4096

static i2c_master_bus_handle_t s_i2c_bus;
static bool s_spi_ready;
static bool s_cs_ready;

static bool pin_ok(int gpio, bool output, const char *what)
{
    bool ok = output ? GPIO_IS_VALID_OUTPUT_GPIO(gpio) : GPIO_IS_VALID_GPIO(gpio);
    if (!ok) {
        ESP_LOGE(TAG, "%s: GPIO %d is not a valid %s pin on %s; fix it in menuconfig "
                 "(Smart bin: board wiring)", what, gpio, output ? "output" : "input",
                 CONFIG_IDF_TARGET);
    }
    return ok;
}

/*
 * Hold the camera chip select high (inactive) until the camera driver adds
 * its SPI device and takes the pin over, so the camera ignores the bus while
 * it is being set up.
 */
static esp_err_t init_cam_cs(void)
{
    if (!pin_ok(CONFIG_SMARTBIN_PIN_CAM_CS, true, "SMARTBIN_PIN_CAM_CS")) {
        return ESP_ERR_INVALID_ARG;
    }
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_SMARTBIN_PIN_CAM_CS,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_set_level(CONFIG_SMARTBIN_PIN_CAM_CS, 1);
    esp_err_t err = gpio_config(&io);
    if (err == ESP_OK) {
        err = gpio_set_level(CONFIG_SMARTBIN_PIN_CAM_CS, 1);
    }
    return err;
}

static esp_err_t init_i2c(void)
{
    if (!pin_ok(CONFIG_SMARTBIN_PIN_I2C_SDA, true, "SMARTBIN_PIN_I2C_SDA") ||
        !pin_ok(CONFIG_SMARTBIN_PIN_I2C_SCL, true, "SMARTBIN_PIN_I2C_SCL")) {
        return ESP_ERR_INVALID_ARG;
    }
    const i2c_master_bus_config_t cfg = {
        .i2c_port = CONFIG_SMARTBIN_I2C_PORT,
        .sda_io_num = CONFIG_SMARTBIN_PIN_I2C_SDA,
        .scl_io_num = CONFIG_SMARTBIN_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0, /* synchronous transactions only */
        .flags = {
            .enable_internal_pullup = BOARD_I2C_PULLUPS,
        },
    };
    return i2c_new_master_bus(&cfg, &s_i2c_bus);
}

static esp_err_t init_spi(void)
{
    if (!pin_ok(CONFIG_SMARTBIN_PIN_SPI_SCLK, true, "SMARTBIN_PIN_SPI_SCLK") ||
        !pin_ok(CONFIG_SMARTBIN_PIN_SPI_MOSI, true, "SMARTBIN_PIN_SPI_MOSI") ||
        !pin_ok(CONFIG_SMARTBIN_PIN_SPI_MISO, false, "SMARTBIN_PIN_SPI_MISO")) {
        return ESP_ERR_INVALID_ARG;
    }
    const spi_bus_config_t cfg = {
        .mosi_io_num = CONFIG_SMARTBIN_PIN_SPI_MOSI,
        .miso_io_num = CONFIG_SMARTBIN_PIN_SPI_MISO,
        .sclk_io_num = CONFIG_SMARTBIN_PIN_SPI_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = BOARD_SPI_MAX_TRANSFER,
        .flags = SPICOMMON_BUSFLAG_MASTER,
        .intr_flags = 0,
    };
    return spi_bus_initialize(BOARD_SPI_HOST, &cfg, SPI_DMA_CH_AUTO);
}

/*
 * Called once from app_main. Each bus is set up independently, so a bad
 * I2C pin does not stop an SPI-only camera. Returns the first error. A
 * later call only retries the parts that failed, and returns ESP_OK once
 * everything is up.
 */
esp_err_t board_init(void)
{
    esp_err_t first_err = ESP_OK;

    if (!s_cs_ready) {
        esp_err_t err = init_cam_cs();
        if (err == ESP_OK) {
            s_cs_ready = true;
        } else {
            ESP_LOGE(TAG, "camera CS GPIO %d: %s", CONFIG_SMARTBIN_PIN_CAM_CS, esp_err_to_name(err));
            first_err = err;
        }
    }

    if (s_i2c_bus == NULL) {
        esp_err_t err = init_i2c();
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "I2C port %d: SDA %d, SCL %d, internal pull-ups %s, devices at %d Hz",
                     CONFIG_SMARTBIN_I2C_PORT, CONFIG_SMARTBIN_PIN_I2C_SDA,
                     CONFIG_SMARTBIN_PIN_I2C_SCL, BOARD_I2C_PULLUPS ? "on" : "off",
                     CONFIG_SMARTBIN_I2C_FREQ_HZ);
        } else {
            s_i2c_bus = NULL;
            ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
            if (first_err == ESP_OK) {
                first_err = err;
            }
        }
    }

    if (!s_spi_ready) {
        esp_err_t err = init_spi();
        if (err == ESP_OK) {
            s_spi_ready = true;
            ESP_LOGI(TAG, "SPI%d: SCLK %d, MISO %d, MOSI %d, camera CS %d, DMA auto, max transfer %d",
                     CONFIG_SMARTBIN_SPI_HOST, CONFIG_SMARTBIN_PIN_SPI_SCLK,
                     CONFIG_SMARTBIN_PIN_SPI_MISO, CONFIG_SMARTBIN_PIN_SPI_MOSI,
                     CONFIG_SMARTBIN_PIN_CAM_CS, BOARD_SPI_MAX_TRANSFER);
        } else {
            ESP_LOGE(TAG, "SPI%d bus init failed: %s", CONFIG_SMARTBIN_SPI_HOST, esp_err_to_name(err));
            if (first_err == ESP_OK) {
                first_err = err;
            }
        }
    }

    return first_err;
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_i2c_bus;
}

spi_host_device_t board_spi_host(void)
{
    return BOARD_SPI_HOST;
}
