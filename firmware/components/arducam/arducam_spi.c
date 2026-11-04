/*
 * arducam_spi.c - SPI access to an Arducam FIFO controller. See arducam_spi.h.
 *
 * Written for this project. The framing (write bit 0x80, burst command 0x3C,
 * the Mega's dummy bytes) follows the MIT-licensed Arducam Mega SDK and
 * Arducam's register documentation; see THIRD_PARTY.md. No upstream code is
 * copied here. Untested on hardware.
 */
#include <stdbool.h>
#include <string.h>

#include "arducam_spi.h"
#include "board.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define REG_WRITE_BIT 0x80
/* FF D8 must start within this many bytes of the FIFO. Upstream examples
 * disagree on whether a dummy byte comes first, so we search instead. */
#define SOI_WINDOW 16
/* Register polls before wait_reg starts sleeping a tick between reads. */
#define SPIN_POLLS 32
/* 64 covers the cache-line rule of targets whose internal RAM is cached;
 * plain ESP32/S3/C3 only need 4. */
#define BOUNCE_ALIGN 64

_Static_assert(ARDUCAM_SPI_CHUNK % 4 == 0, "chunk must be a whole number of words");

static spi_device_handle_t s_dev;
static uint8_t *s_bounce;
static arducam_spi_proto_t s_proto = { .tag = "arducam" };

/*
 * The one transaction descriptor, static on purpose: with SPI_TRANS_USE_TXDATA
 * or _RXDATA the DMA reads/writes the descriptor itself, and if the calling
 * task's stack were in PSRAM the SPI driver would heap-allocate a bounce
 * buffer on every transfer. Static data is always internal RAM. The single
 * caller guaranteed by camera.h makes sharing it safe.
 */
static spi_transaction_t s_trans;

esp_err_t arducam_spi_attach(const arducam_spi_proto_t *proto)
{
    if (proto == NULL || proto->read_dummy > 2 || proto->burst_dummy > 3) {
        return ESP_ERR_INVALID_ARG; /* register reads must fit in rx_data[4] */
    }
    if (s_dev != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_proto = *proto;
    if (s_proto.tag == NULL) {
        s_proto.tag = "arducam";
    }

    /*
     * The bounce buffer: the frame buffer we are handed may be in PSRAM,
     * which classic-ESP32 DMA cannot reach, and then the SPI driver would
     * malloc a temporary buffer for every chunk. Allocated once here; the
     * per-frame path allocates nothing. The cost is one memcpy per chunk,
     * roughly 20 us per 4 KiB against roughly 4 ms of SPI time at 8 MHz
     * (both estimates).
     */
    s_bounce = heap_caps_aligned_calloc(BOUNCE_ALIGN, 1, ARDUCAM_SPI_CHUNK,
                                        MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (s_bounce == NULL) {
        ESP_LOGE(s_proto.tag, "no internal DMA memory for the %d-byte SPI bounce buffer",
                 ARDUCAM_SPI_CHUNK);
        return ESP_ERR_NO_MEM;
    }

    const spi_device_interface_config_t devcfg = {
        .mode = 0, /* both modules use SPI mode 0 */
        .clock_speed_hz = CONFIG_SMARTBIN_CAM_SPI_CLOCK_HZ,
        .spics_io_num = CONFIG_SMARTBIN_PIN_CAM_CS,
        .queue_size = 1, /* one transfer at a time */
    };
    esp_err_t err = spi_bus_add_device(board_spi_host(), &devcfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(s_proto.tag, "spi_bus_add_device failed: %s (was board_init() called?)",
                 esp_err_to_name(err));
        s_dev = NULL;
        heap_caps_free(s_bounce);
        s_bounce = NULL;
        return err;
    }
    /* SPIn_HOST is n - 1 in ESP-IDF's enum; print the n that Kconfig uses. */
    ESP_LOGI(s_proto.tag, "on SPI%d, CS GPIO %d, requested clock %d Hz",
             (int)board_spi_host() + 1, CONFIG_SMARTBIN_PIN_CAM_CS, CONFIG_SMARTBIN_CAM_SPI_CLOCK_HZ);
    return ESP_OK;
}

void arducam_spi_detach(void)
{
    if (s_dev != NULL) {
        spi_bus_remove_device(s_dev);
        s_dev = NULL;
    }
    if (s_bounce != NULL) {
        heap_caps_free(s_bounce);
        s_bounce = NULL;
    }
}

/*
 * About timeouts on SPI transfers: the ESP32 is the SPI master and clocks
 * every bit itself, so a transfer of n bytes ends after about n * 8 / f_SCLK
 * (4096 bytes at 8 MHz: about 4 ms) whatever the camera does; the camera
 * cannot stall it. ESP-IDF's SPI calls only wait on that hardware completion
 * and on the bus lock, and spi_device_acquire_bus() only accepts
 * portMAX_DELAY. Nothing else is on this SPI bus in this design, so the lock
 * is never contended. The waits that can really hang (capture done, the
 * Mega's sensor-I2C idle flag, SCCB) all have explicit timeouts.
 */

esp_err_t arducam_spi_write_reg(uint8_t addr, uint8_t val)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_trans, 0, sizeof(s_trans));
    s_trans.flags = SPI_TRANS_USE_TXDATA;
    s_trans.length = 16;
    s_trans.tx_data[0] = addr | REG_WRITE_BIT;
    s_trans.tx_data[1] = val;
    return spi_device_polling_transmit(s_dev, &s_trans);
}

esp_err_t arducam_spi_read_reg(uint8_t addr, uint8_t *val)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const unsigned nbytes = 2u + s_proto.read_dummy; /* addr, dummies, value */
    memset(&s_trans, 0, sizeof(s_trans));
    s_trans.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
    s_trans.length = 8u * nbytes;
    s_trans.rxlength = 8u * nbytes;
    s_trans.tx_data[0] = addr & (uint8_t)~REG_WRITE_BIT; /* the rest are 0x00 */
    esp_err_t err = spi_device_polling_transmit(s_dev, &s_trans);
    if (err == ESP_OK) {
        *val = s_trans.rx_data[nbytes - 1];
    }
    return err;
}

esp_err_t arducam_spi_wait_reg(uint8_t addr, uint8_t mask, uint8_t want, uint32_t timeout_ms)
{
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (unsigned polls = 0;; polls++) {
        uint8_t v = 0;
        esp_err_t err = arducam_spi_read_reg(addr, &v);
        if (err != ESP_OK) {
            return err;
        }
        if ((v & mask) == want) {
            return ESP_OK;
        }
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        if (polls >= SPIN_POLLS) {
            vTaskDelay(1); /* not pdMS_TO_TICKS(): small values round to 0 at 100 Hz */
        }
    }
}

/* Index i in [from, to - 1) where b[i] == 0xFF and b[i + 1] == second. */
static size_t find_marker(const uint8_t *b, size_t from, size_t to, uint8_t second)
{
    for (size_t i = from; i + 1 < to; i++) {
        if (b[i] == 0xFF && b[i + 1] == second) {
            return i;
        }
    }
    return SIZE_MAX;
}

esp_err_t arducam_spi_read_jpeg(uint32_t fifo_len, uint8_t *buf, size_t cap, size_t *len)
{
    if (s_dev == NULL || s_bounce == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (buf == NULL || len == NULL || cap < 4) {
        return ESP_ERR_INVALID_ARG;
    }
    *len = 0;
    if (fifo_len == 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* Never read more than fits; the JPEG may still end inside cap even when
     * the FIFO (with its padding) is longer. */
    const size_t want = (fifo_len < cap) ? fifo_len : cap;

    /*
     * CS must stay low from the burst command to the last byte: raising it
     * ends the burst. A frame is many 4 KiB DMA chunks, so we choose
     * spi_device_acquire_bus() + SPI_TRANS_CS_KEEP_ACTIVE over a manually
     * driven CS GPIO:
     *  - Acquiring the bus is needed either way. Without it the driver may
     *    run another device's transfer between two of our chunks; with a
     *    manual CS held low, the camera would read that traffic as FIFO
     *    clocks and lose bytes. With the bus held, nothing else runs.
     *  - CS stays owned by the SPI driver (spics_io_num in the device
     *    config), so register accesses keep their normal per-transfer CS
     *    and nobody has to keep a GPIO in step with DMA completion.
     *  - It is the documented ESP-IDF way to merge transfers under one CS.
     * Every chunk but the last carries KEEP_ACTIVE; the last one, or a 1-byte
     * closing transfer when we stop early, lets CS go high again.
     */
    esp_err_t err = spi_device_acquire_bus(s_dev, portMAX_DELAY);
    if (err != ESP_OK) {
        return err;
    }

    memset(&s_trans, 0, sizeof(s_trans));
    s_trans.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    s_trans.length = 8u * (1u + s_proto.burst_dummy); /* command, then 0x00 dummies */
    s_trans.tx_data[0] = ARDUCAM_CMD_BURST_FIFO_READ;
    err = spi_device_polling_transmit(s_dev, &s_trans);
    bool cs_held = (err == ESP_OK);

    size_t got = 0;
    size_t soi = SIZE_MAX;
    size_t eoi = SIZE_MAX;
    size_t scan = 0;
    while (err == ESP_OK && got < want) {
        const size_t n = (want - got < ARDUCAM_SPI_CHUNK) ? (want - got) : ARDUCAM_SPI_CHUNK;
        const bool last = (got + n == want);
        /* Whole words keep every SPI driver version from re-allocating the
         * DMA buffer. The up to 3 extra bytes come from past the end of the
         * FIFO (or the next chunk) and are discarded; the bounce buffer
         * holds a full chunk, so this never overflows. */
        const size_t nxfer = (n + 3u) & ~(size_t)3u;

        memset(&s_trans, 0, sizeof(s_trans));
        s_trans.flags = last ? 0 : SPI_TRANS_CS_KEEP_ACTIVE;
        s_trans.length = 8u * nxfer; /* no tx_buffer: MOSI phase skipped */
        s_trans.rxlength = 8u * nxfer;
        s_trans.rx_buffer = s_bounce;
        /* Interrupt-driven, so the task sleeps for the ~4 ms of each chunk
         * instead of busy-waiting. */
        err = spi_device_transmit(s_dev, &s_trans);
        if (err != ESP_OK) {
            break;
        }
        if (last) {
            cs_held = false;
        }
        memcpy(buf + got, s_bounce, n);
        got += n;

        if (soi == SIZE_MAX) {
            soi = find_marker(buf, 0, (got < SOI_WINDOW + 1) ? got : SOI_WINDOW + 1, 0xD8);
            if (soi == SIZE_MAX) {
                if (got > SOI_WINDOW) {
                    break; /* not a JPEG; stop reading */
                }
                continue;
            }
            scan = soi + 2;
        }
        eoi = find_marker(buf, scan, got, 0xD9);
        if (eoi != SIZE_MAX) {
            break; /* the rest is FIFO padding */
        }
        if (got - 1 > scan) {
            scan = got - 1; /* re-check an FF that ends this chunk */
        }
    }

    if (cs_held) {
        /* We stopped before the planned last chunk (EOI found, bad frame or
         * an error): one throw-away byte without KEEP_ACTIVE releases CS.
         * The extra FIFO clock is harmless; the next capture resets it. */
        memset(&s_trans, 0, sizeof(s_trans));
        s_trans.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        s_trans.length = 8;
        s_trans.rxlength = 8;
        esp_err_t close_err = spi_device_polling_transmit(s_dev, &s_trans);
        if (err == ESP_OK) {
            err = close_err;
        }
    }
    spi_device_release_bus(s_dev);

    if (err != ESP_OK) {
        ESP_LOGW(s_proto.tag, "FIFO burst read failed: %s", esp_err_to_name(err));
        return err;
    }
    if (soi == SIZE_MAX) {
        ESP_LOGW(s_proto.tag, "no JPEG start (FF D8) in the first %d bytes of a %u-byte FIFO",
                 SOI_WINDOW, (unsigned)fifo_len);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (eoi == SIZE_MAX) {
        if (fifo_len > cap) {
            ESP_LOGW(s_proto.tag, "frame dropped: FIFO holds %u bytes, buffer is %u",
                     (unsigned)fifo_len, (unsigned)cap);
            return ESP_ERR_INVALID_SIZE;
        }
        ESP_LOGW(s_proto.tag, "no JPEG end (FF D9) in a %u-byte FIFO", (unsigned)fifo_len);
        return ESP_ERR_INVALID_RESPONSE;
    }

    const size_t jpeg_len = eoi + 2 - soi;
    if (soi > 0) {
        memmove(buf, buf + soi, jpeg_len);
    }
    *len = jpeg_len;
    return ESP_OK;
}
