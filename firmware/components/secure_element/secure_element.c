/*
 * secure_element.c - read-only ATECC608A access on the board I2C bus.
 *
 * What goes on the wire (full list and sources in docs/security.md):
 *   - wake pulse: i2c_master_probe() of address 0x00 (address byte only)
 *   - presence / busy polling: i2c_master_probe() of the chip address
 *   - reads of response packets
 *   - writes, all checked by se_tx_is_permitted():
 *       word address 0x00 (reset I/O counter), 0x01 (sleep),
 *       Info(Revision), Read 32 bytes of config block 0..3 or OTP block 0,
 *       GenKey in public-key mode (0x00) for slot 0..15
 * Nothing here writes a zone, locks, generates a key or changes the I2C
 * address. Nothing is written to a device on a probed address until it has
 * answered with a CRC-valid CryptoAuth packet.
 *
 * Not compiled or run on hardware yet.
 */
#include "secure_element.h"

#include <string.h>

#include "sdkconfig.h"

#if CONFIG_SMARTBIN_SE_ENABLE

#include "board.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "se_proto.h"

static const char *TAG = "se";

/* Timing (sources in docs/security.md, "Timing"). */
#define SE_XFER_TIMEOUT_MS   50   /* per I2C transaction */
#define SE_T_WHI_US          1500 /* wake-high delay before talking (cryptoauthlib wake_delay) */
#define SE_POST_DELAY_MS     25   /* wake reply delayed by power-on self test (ATCA_POST_DELAY_MSEC) */
#define SE_POLL_MS           2    /* ATCA_POLLING_FREQUENCY_TIME_MSEC; at least one tick in practice */
#define SE_LOCK_TIMEOUT_MS   3000
#define SE_CMD_ATTEMPTS      2

/* cryptoauthlib hal_check_wake() literal for a self-test failure reply. */
static const uint8_t k_selftest_fail_raw[4] = { 0x04, 0x07, 0xC4, 0x40 };

typedef enum { ID_NONE, ID_CRYPTOAUTH, ID_SELFTEST_FAIL } id_result_t;

static portMUX_TYPE s_info_mux = portMUX_INITIALIZER_UNLOCKED;
static se_info_t s_info = { .variant = "unknown" };

/* Everything below is used only with s_lock held. */
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev; /* non-NULL only after a complete probe */
static uint8_t s_addr;
static se_config_t s_cfg;

static void se_publish(const se_info_t *info)
{
    portENTER_CRITICAL(&s_info_mux);
    s_info = *info;
    portEXIT_CRITICAL(&s_info_mux);
}

static void se_sleep_ms(uint32_t ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t > 0 ? t : 1);
}

static void to_hex(const uint8_t *b, size_t n, char *out)
{
    static const char digits[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = digits[b[i] >> 4];
        out[2 * i + 1] = digits[b[i] & 0x0F];
    }
    out[2 * n] = '\0';
}

/* The only path that writes bytes to the chip. */
static esp_err_t se_write(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t len)
{
    if (!se_tx_is_permitted(tx, len)) {
        ESP_LOGE(TAG, "refusing a write outside the read-only command set");
        return ESP_ERR_INVALID_ARG;
    }
    return i2c_master_transmit(dev, tx, len, SE_XFER_TIMEOUT_MS);
}

/*
 * Read one response packet: first_chunk bytes, then the rest as given by
 * the count byte (the chip continues from its I/O address counter, as
 * cryptoauthlib calib_execute_receive() relies on).
 */
static esp_err_t se_read_packet(i2c_master_dev_handle_t dev, size_t first_chunk,
                                uint8_t *rsp, size_t cap, size_t *len)
{
    esp_err_t err = i2c_master_receive(dev, rsp, first_chunk, SE_XFER_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    const size_t count = rsp[0];
    if (count < SE_RSP_MIN || count > cap || count < first_chunk) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (count > first_chunk) {
        err = i2c_master_receive(dev, rsp + first_chunk, count - first_chunk, SE_XFER_TIMEOUT_MS);
        if (err != ESP_OK) {
            return err;
        }
    }
    *len = count;
    return ESP_OK;
}

/*
 * Wake: the probe sends START + address byte 0x00, which holds SDA low for
 * 8 bit times. i2c_master_probe() has no device handle and always clocks at
 * a fixed 100 kHz (esp_driver_i2c/i2c_master.c: line 1152 at tag v5.3,
 * line 1393 at v5.5.6), whatever CONFIG_SMARTBIN_I2C_FREQ_HZ is, so the low
 * time is ~80 us, above the 60 us tWLO. No slower clock and no extra device
 * handle are needed. If a later ESP-IDF drops that fixed probe clock, the
 * fallback is a device at address 0x00 with scl_speed_hz <= 100 kHz and
 * flags.disable_ack_check set. Nothing is expected to ACK, so the result is
 * ignored. Then wait tWHI. The chip's own device handle (se_identify) uses
 * CONFIG_SMARTBIN_I2C_FREQ_HZ.
 */
static void se_wake_pulse(void)
{
    (void)i2c_master_probe(s_bus, 0x00, SE_XFER_TIMEOUT_MS);
    esp_rom_delay_us(SE_T_WHI_US);
}

/* Address-only probe: ACK means awake and not busy. Quiet on NACK. */
static bool se_acks(uint8_t addr)
{
    return i2c_master_probe(s_bus, addr, SE_XFER_TIMEOUT_MS) == ESP_OK;
}

static esp_err_t se_session_begin(void)
{
    se_wake_pulse();
    if (se_acks(s_addr)) {
        return ESP_OK;
    }
    se_sleep_ms(SE_POST_DELAY_MS);
    return se_acks(s_addr) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static void se_session_end(void)
{
    const uint8_t wa = SE_WA_SLEEP;
    if (se_write(s_dev, &wa, 1) != ESP_OK) {
        ESP_LOGW(TAG, "sleep not acknowledged; the chip's watchdog will put it to sleep");
    }
}

static esp_err_t status_to_err(uint8_t status)
{
    switch (status) {
    case SE_STATUS_PARSE_ERROR:   return ESP_ERR_INVALID_ARG;
    case SE_STATUS_EXEC_ERROR:    return ESP_ERR_INVALID_STATE;
    case SE_STATUS_SELFTEST_FAIL: return ESP_ERR_INVALID_STATE;
    case SE_STATUS_COMM_ERROR:    return ESP_ERR_INVALID_CRC;
    default:                      return ESP_ERR_INVALID_RESPONSE;
    }
}

static void cmd_timing(se_cmd_t cmd, uint32_t *first_ms, uint32_t *max_ms)
{
    if (cmd == SE_CMD_GENKEY_PUBLIC) {
        /* cryptoauthlib 608 table: 115 / 215 / 653 ms at clock divider M0 / M1 / M2. */
        *first_ms = 20;
        *max_ms = 1000;
    } else {
        /* Info and Read: 5 ms in the same table. */
        *first_ms = 1;
        *max_ms = 50;
    }
}

/* Send one command in an open session and fetch its data. Read-only commands only. */
static esp_err_t se_exec(se_cmd_t cmd, uint16_t arg, uint8_t *data)
{
    uint8_t tx[SE_TX_MAX];
    const size_t txlen = se_build_cmd(cmd, arg, tx, sizeof(tx));
    const size_t want = se_cmd_rsp_data_len(cmd);
    uint32_t first_ms;
    uint32_t max_ms;
    esp_err_t err = ESP_FAIL;

    if (txlen == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cmd_timing(cmd, &first_ms, &max_ms);

    for (int attempt = 0; attempt < SE_CMD_ATTEMPTS; attempt++) {
        if (attempt > 0) {
            /* The chip may have gone back to sleep (watchdog) or lost the packet. */
            (void)se_session_begin();
        }
        err = se_write(s_dev, tx, txlen);
        if (err != ESP_OK) {
            continue;
        }

        se_sleep_ms(first_ms);
        const TickType_t start = xTaskGetTickCount();
        const TickType_t limit = pdMS_TO_TICKS(max_ms) + 1;
        bool ready = false;
        for (;;) {
            if (se_acks(s_addr)) {
                ready = true;
                break;
            }
            if ((TickType_t)(xTaskGetTickCount() - start) > limit) {
                break;
            }
            se_sleep_ms(SE_POLL_MS);
        }
        if (!ready) {
            err = ESP_ERR_TIMEOUT;
            continue;
        }

        const uint8_t wa_reset = SE_WA_RESET;
        uint8_t rsp[SE_RSP_MAX];
        size_t len = 0;
        err = se_write(s_dev, &wa_reset, 1);
        if (err == ESP_OK) {
            err = se_read_packet(s_dev, 1, rsp, sizeof(rsp), &len);
        }
        if (err != ESP_OK) {
            continue;
        }

        uint8_t status = 0;
        switch (se_check_response(rsp, len, want, &status)) {
        case SE_RSP_DATA:
            memcpy(data, &rsp[1], want);
            return ESP_OK;
        case SE_RSP_STATUS:
            err = status_to_err(status);
            if (status == SE_STATUS_COMM_ERROR || status == SE_STATUS_WAKE_OK) {
                continue; /* packet not received intact: resend */
            }
            ESP_LOGD(TAG, "command %d: chip status 0x%02x", (int)cmd, (unsigned)status);
            return err; /* a definite answer from the chip */
        default:
            err = ESP_ERR_INVALID_CRC;
            continue;
        }
    }
    return err;
}

/*
 * Is a CryptoAuth device at addr? Wakes the bus, probes, reads one packet.
 * Writes nothing to the address. On success the chip is awake and *out_dev
 * is a device handle the caller owns.
 */
static id_result_t se_identify(uint8_t addr, i2c_master_dev_handle_t *out_dev)
{
    se_wake_pulse();
    if (!se_acks(addr)) {
        se_sleep_ms(SE_POST_DELAY_MS);
        if (!se_acks(addr)) {
            return ID_NONE;
        }
    }

    const i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = CONFIG_SMARTBIN_I2C_FREQ_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) {
        return ID_NONE;
    }

    /* Normally the 4-byte wake reply; a stale response if the chip was already awake. */
    uint8_t rsp[SE_RSP_MAX];
    size_t len = 0;
    id_result_t res = ID_NONE;
    if (se_read_packet(dev, SE_RSP_MIN, rsp, sizeof(rsp), &len) == ESP_OK) {
        uint8_t status = 0;
        if (len == SE_RSP_MIN && memcmp(rsp, k_selftest_fail_raw, SE_RSP_MIN) == 0) {
            res = ID_SELFTEST_FAIL;
        } else {
            switch (se_check_response(rsp, len, len - 3, &status)) {
            case SE_RSP_STATUS:
                res = (status == SE_STATUS_SELFTEST_FAIL) ? ID_SELFTEST_FAIL : ID_CRYPTOAUTH;
                break;
            case SE_RSP_DATA:
                res = ID_CRYPTOAUTH;
                break;
            default:
                break;
            }
        }
    }

    if (res == ID_NONE) {
        ESP_LOGD(TAG, "0x%02x ACKs but did not answer like an ATECC", (unsigned)addr);
        (void)i2c_master_bus_rm_device(dev);
    } else {
        *out_dev = dev;
    }
    return res;
}

static void se_release_dev(void)
{
    if (s_dev != NULL) {
        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }
}

/*
 * With the chip at s_addr awake (se_identify() succeeded): read Info, the
 * config zone and, when the data zone is locked, OTP block 0; fill *info.
 */
static esp_err_t se_read_identity(id_result_t id, se_info_t *info)
{
    char rev[9];
    char sn[19];
    uint8_t cfg[SE_CONFIG_SIZE];
    uint8_t otp[SE_BLOCK_SIZE];
    const uint8_t *otp_code = NULL;
    esp_err_t err;

    if (id == ID_SELFTEST_FAIL) {
        ESP_LOGE(TAG, "chip at 0x%02x reports a self-test failure", (unsigned)s_addr);
        return ESP_ERR_INVALID_STATE;
    }

    err = se_exec(SE_CMD_INFO_REVISION, 0, info->revision);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Info at 0x%02x failed: %s", (unsigned)s_addr, esp_err_to_name(err));
        return err;
    }
    to_hex(info->revision, 4, rev);
    if (info->revision[2] != SE_REV_FAMILY_ATECC608) {
        ESP_LOGW(TAG, "device at 0x%02x has revision %s, not an ATECC608; reading nothing more",
                 (unsigned)s_addr, rev);
        return ESP_ERR_NOT_SUPPORTED;
    }

    for (uint16_t b = 0; b < SE_CONFIG_SIZE / SE_BLOCK_SIZE; b++) {
        err = se_exec(SE_CMD_READ_CONFIG_BLOCK, b, &cfg[b * SE_BLOCK_SIZE]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "reading config block %u failed: %s", (unsigned)b, esp_err_to_name(err));
            return err;
        }
    }
    se_parse_config(cfg, &s_cfg);

    /* The OTP zone is readable only once the data zone is locked. */
    if (s_cfg.data_locked) {
        if (se_exec(SE_CMD_READ_OTP_BLOCK, 0, otp) == ESP_OK) {
            otp_code = otp;
        } else {
            ESP_LOGW(TAG, "OTP block 0 not readable; the variant guess uses the address only");
        }
    }

    memcpy(info->serial, s_cfg.serial, sizeof(info->serial));
    info->config_locked = s_cfg.config_locked;
    info->data_locked = s_cfg.data_locked;
    info->variant = se_guess_variant(s_addr, &s_cfg, otp_code);

    to_hex(info->serial, 9, sn);
    ESP_LOGI(TAG, "ATECC608 at 0x%02x: revision %s, serial %s, config %s, data %s, "
             "I2C_Address byte 0x%02x, ChipMode 0x%02x, variant %s (a guess)",
             (unsigned)s_addr, rev, sn,
             info->config_locked ? "locked" : "unlocked",
             info->data_locked ? "locked" : "unlocked",
             (unsigned)s_cfg.i2c_address_byte, (unsigned)s_cfg.chip_mode, info->variant);
    if (!se_serial_looks_valid(info->serial)) {
        ESP_LOGW(TAG, "serial number lacks the fixed 01 23 .. EE bytes");
    }
    return ESP_OK;
}

static esp_err_t se_init_locked(void)
{
    se_info_t info = { .variant = "unknown" };

    if (s_dev != NULL) {
        return ESP_OK; /* already probed successfully */
    }

    s_bus = board_i2c_bus();
    if (s_bus == NULL) {
        ESP_LOGW(TAG, "board I2C bus not ready; call board_init() first");
        se_publish(&info);
        return ESP_ERR_INVALID_STATE;
    }

#if CONFIG_SMARTBIN_SE_I2C_ADDR != 0
    const int fixed = CONFIG_SMARTBIN_SE_I2C_ADDR;
    if (fixed < 0x08 || fixed > 0x77) {
        ESP_LOGE(TAG, "SMARTBIN_SE_I2C_ADDR %d is not a usable 7-bit address", fixed);
        se_publish(&info);
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t addrs[] = { (uint8_t)fixed };
#else
    /* TNGTLS, TFLXTLS, blank/TrustCUSTOM, TrustMANAGER (docs/security.md). */
    const uint8_t addrs[] = { 0x35, 0x36, 0x60, 0x38 };
#endif

    i2c_master_dev_handle_t dev = NULL;
    id_result_t id = ID_NONE;
    for (size_t i = 0; i < sizeof(addrs) && id == ID_NONE; i++) {
        id = se_identify(addrs[i], &dev);
        if (id != ID_NONE) {
            s_addr = addrs[i];
        }
    }
    if (id == ID_NONE) {
        ESP_LOGI(TAG, "no ATECC608A answered on the board I2C bus");
        se_publish(&info);
        return ESP_ERR_NOT_FOUND;
    }

    s_dev = dev;
    info.present = true;
    info.i2c_addr = s_addr;

    const esp_err_t err = se_read_identity(id, &info);
    se_session_end();
    if (err != ESP_OK) {
        se_release_dev(); /* a later se_init() probes again */
    }
    se_publish(&info);
    return err;
}

esp_err_t se_init(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(SE_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = se_init_locked();
    xSemaphoreGive(s_lock);
    return err;
}

void se_get_info(se_info_t *out)
{
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_info_mux);
    *out = s_info;
    portEXIT_CRITICAL(&s_info_mux);
}

esp_err_t se_get_pubkey(uint16_t slot, uint8_t pubkey[64])
{
    esp_err_t err;

    if (pubkey == NULL || slot >= SE_SLOT_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE; /* se_init() never ran */
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(SE_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    if (s_dev == NULL) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        switch (se_pubkey_allowed(&s_cfg, slot)) {
        case SE_PUBKEY_OK:
            err = se_session_begin();
            if (err == ESP_OK) {
                err = se_exec(SE_CMD_GENKEY_PUBLIC, slot, pubkey);
                se_session_end();
            }
            break;
        case SE_PUBKEY_CONFIG_UNLOCKED:
            err = ESP_ERR_INVALID_STATE;
            break;
        default:
            err = ESP_ERR_NOT_SUPPORTED; /* not a P-256 private key whose public key may be computed */
            break;
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "public key of slot %u: %s", (unsigned)slot, esp_err_to_name(err));
        }
    }

    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        memset(pubkey, 0, SE_PUBKEY_SIZE);
    }
    return err;
}

#else /* !CONFIG_SMARTBIN_SE_ENABLE */

esp_err_t se_init(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

void se_get_info(se_info_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->variant = "unknown";
    }
}

esp_err_t se_get_pubkey(uint16_t slot, uint8_t pubkey[64])
{
    (void)slot;
    (void)pubkey;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif /* CONFIG_SMARTBIN_SE_ENABLE */
