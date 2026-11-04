/*
 * Host behaviour test for secure_element.c against a simulated ATECC608A.
 *
 * The idf_stubs/ headers stand in for ESP-IDF; this file implements them
 * with a fake I2C bus and a fake chip. It is a model written from the
 * cryptoauthlib source, not a hardware capture: it checks our sequencing
 * and the read-only rule, not the real chip's behaviour.
 *
 * One scenario per process (secure_element.c keeps static state):
 *   test_se_glue <scenario>
 */
#include "../se_proto.h"
#include "board.h"
#include "secure_element.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/semphr.h"
#include "freertos/task.h"

static int g_fail;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
                    #cond);                                                  \
        }                                                                    \
    } while (0)

/* ---------------------------------------------------------------- fake time */

static TickType_t g_ticks;
void vTaskDelay(const TickType_t t) { g_ticks += t; }
TickType_t xTaskGetTickCount(void) { return g_ticks; }
void esp_rom_delay_us(uint32_t us) { (void)us; }

/* ------------------------------------------------- fake FreeRTOS primitives */

static int g_lock_depth;
static int g_crit_depth;
static int g_dummy_sem;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf)
{
    (void)buf;
    return (SemaphoreHandle_t)(void *)&g_dummy_sem;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t)
{
    (void)s;
    (void)t;
    g_lock_depth++;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    (void)s;
    g_lock_depth--;
    return pdTRUE;
}
void vPortEnterCritical(portMUX_TYPE *m) { (void)m; g_crit_depth++; }
void vPortExitCritical(portMUX_TYPE *m) { (void)m; g_crit_depth--; }
const char *esp_err_to_name(esp_err_t code) { (void)code; return "ERR"; }

/* ------------------------------------------------------------- fake chip */

#define WATCHDOG_TICKS 130 /* ~1.3 s at 100 Hz */

typedef struct {
    bool present;
    uint8_t addr;
    bool awake;
    TickType_t wake_tick;
    bool selftest_raw;   /* answer wake with cryptoauthlib's literal 04 07 C4 40 */
    int busy_per_cmd;    /* probes NACKed after a command */
    int busy_genkey;
    int busy;
    uint8_t rev[4];
    uint8_t config[128];
    uint8_t otp[64];
    uint8_t pubkey[16][64];
    uint8_t out[80];
    size_t out_len;
    size_t out_pos;
    int cmd_count[256];
    int sleeps;
} chip_t;

static chip_t g_chip;

/* Something else on the bus that ACKs and returns junk. */
static bool g_junk_present;
static uint8_t g_junk_addr;
static int g_writes_to_junk;

static bool g_bus_missing;
static int g_bus_obj;
static int g_bad_writes;          /* writes outside the permitted set */
static int g_write_before_read;   /* writes to a device handle never read from */
static int g_wake_pulses;

struct i2c_master_dev_t {
    bool used;
    uint16_t addr;
    bool has_read;
};
static struct i2c_master_dev_t g_devs[8];
static int g_devs_live;

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return g_bus_missing ? NULL : (i2c_master_bus_handle_t)(void *)&g_bus_obj;
}
esp_err_t board_init(void) { return ESP_OK; }

static void chip_set_out(const uint8_t *data, size_t n)
{
    g_chip.out[0] = (uint8_t)(n + 3);
    memcpy(&g_chip.out[1], data, n);
    se_crc16(g_chip.out, n + 1, &g_chip.out[n + 1]);
    g_chip.out_len = n + 3;
    g_chip.out_pos = 0;
}

static void chip_set_status(uint8_t status)
{
    chip_set_out(&status, 1);
}

static void chip_watchdog(void)
{
    if (g_chip.awake && (TickType_t)(g_ticks - g_chip.wake_tick) > WATCHDOG_TICKS) {
        g_chip.awake = false;
    }
}

static bool chip_locked_config(void) { return g_chip.config[87] != 0x55; }
static bool chip_locked_data(void) { return g_chip.config[86] != 0x55; }

static void chip_command(const uint8_t *tx, size_t len)
{
    uint8_t crc[2];
    if (len != 8 || tx[1] != 7) {
        g_bad_writes++;
        chip_set_status(SE_STATUS_PARSE_ERROR);
        return;
    }
    se_crc16(&tx[1], 5, crc);
    if (crc[0] != tx[6] || crc[1] != tx[7]) {
        chip_set_status(SE_STATUS_COMM_ERROR);
        return;
    }
    const uint8_t op = tx[2];
    const uint8_t p1 = tx[3];
    const uint16_t p2 = (uint16_t)(tx[4] | (tx[5] << 8));
    g_chip.cmd_count[op]++;
    g_chip.busy = g_chip.busy_per_cmd;

    if (op == 0x30 && p1 == 0x00) {
        chip_set_out(g_chip.rev, 4);
    } else if (op == 0x02 && p1 == 0x80 && (p2 >> 3) < 4) {
        chip_set_out(&g_chip.config[32 * (p2 >> 3)], 32);
    } else if (op == 0x02 && p1 == 0x81 && (p2 >> 3) < 2) {
        if (!chip_locked_data()) {
            chip_set_status(SE_STATUS_EXEC_ERROR);
        } else {
            chip_set_out(&g_chip.otp[32 * (p2 >> 3)], 32);
        }
    } else if (op == 0x40 && p1 == 0x00 && p2 < 16) {
        g_chip.busy = g_chip.busy_genkey;
        if (!chip_locked_config() || !(g_chip.config[96 + 2 * p2] & 0x01)) {
            chip_set_status(SE_STATUS_EXEC_ERROR);
        } else {
            chip_set_out(g_chip.pubkey[p2], 64);
        }
    } else {
        g_bad_writes++; /* anything else is outside the read-only set */
        chip_set_status(SE_STATUS_PARSE_ERROR);
    }
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms)
{
    (void)bus;
    (void)timeout_ms;
    chip_watchdog();
    if (address == 0x00) {
        g_wake_pulses++;
        if (g_chip.present && !g_chip.awake) {
            static const uint8_t wake[4] = { 0x04, 0x11, 0x33, 0x43 };
            static const uint8_t selftest[4] = { 0x04, 0x07, 0xC4, 0x40 };
            g_chip.awake = true;
            g_chip.wake_tick = g_ticks;
            memcpy(g_chip.out, g_chip.selftest_raw ? selftest : wake, 4);
            g_chip.out_len = 4;
            g_chip.out_pos = 0;
        }
        return ESP_ERR_NOT_FOUND;
    }
    if (g_junk_present && address == g_junk_addr) {
        return ESP_OK;
    }
    if (g_chip.present && g_chip.awake && address == g_chip.addr) {
        if (g_chip.busy > 0) {
            g_chip.busy--;
            return ESP_ERR_NOT_FOUND;
        }
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *ret)
{
    (void)bus;
    for (size_t i = 0; i < sizeof(g_devs) / sizeof(g_devs[0]); i++) {
        if (!g_devs[i].used) {
            g_devs[i].used = true;
            g_devs[i].addr = cfg->device_address;
            g_devs[i].has_read = false;
            g_devs_live++;
            CHECK(cfg->dev_addr_length == I2C_ADDR_BIT_LEN_7);
            CHECK(cfg->flags.disable_ack_check == 0);
            *ret = &g_devs[i];
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev)
{
    CHECK(dev->used);
    dev->used = false;
    g_devs_live--;
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    chip_watchdog();
    if (!se_tx_is_permitted(tx, len)) {
        g_bad_writes++;
    }
    if (!dev->has_read) {
        g_write_before_read++;
    }
    if (g_junk_present && dev->addr == g_junk_addr) {
        g_writes_to_junk++;
        return ESP_OK;
    }
    if (!g_chip.present || dev->addr != g_chip.addr || !g_chip.awake || g_chip.busy > 0) {
        return ESP_FAIL; /* NACK */
    }
    if (len == 1) {
        if (tx[0] == SE_WA_RESET) {
            g_chip.out_pos = 0;
        } else if (tx[0] == SE_WA_SLEEP) {
            g_chip.awake = false;
            g_chip.sleeps++;
        } else {
            g_bad_writes++;
        }
        return ESP_OK;
    }
    if (tx[0] != SE_WA_COMMAND) {
        g_bad_writes++;
        return ESP_OK;
    }
    chip_command(tx, len);
    return ESP_OK;
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t *rx, size_t n, int timeout_ms)
{
    (void)timeout_ms;
    chip_watchdog();
    dev->has_read = true;
    if (g_junk_present && dev->addr == g_junk_addr) {
        for (size_t i = 0; i < n; i++) {
            rx[i] = (uint8_t)(0x10 + i); /* count byte 0x10, then garbage */
        }
        return ESP_OK;
    }
    if (!g_chip.present || dev->addr != g_chip.addr || !g_chip.awake || g_chip.busy > 0) {
        return ESP_FAIL;
    }
    for (size_t i = 0; i < n; i++) {
        rx[i] = (g_chip.out_pos < g_chip.out_len) ? g_chip.out[g_chip.out_pos] : 0xFF;
        g_chip.out_pos++;
    }
    return ESP_OK;
}

/* -------------------------------------------------------------- fixtures */

static const uint8_t k_serial[9] = { 0x01, 0x23, 0x9A, 0xBC, 0xDE, 0xF0, 0x12, 0x34, 0xEE };

static void chip_default(uint8_t addr, bool config_locked, bool data_locked)
{
    memset(&g_chip, 0, sizeof(g_chip));
    g_chip.present = true;
    g_chip.addr = addr;
    g_chip.busy_per_cmd = 2;
    g_chip.busy_genkey = 12;
    const uint8_t rev[4] = { 0x00, 0x00, 0x60, 0x03 };
    memcpy(g_chip.rev, rev, 4);
    memcpy(&g_chip.config[0], &k_serial[0], 4);
    memcpy(&g_chip.config[4], rev, 4);
    memcpy(&g_chip.config[8], &k_serial[4], 5);
    g_chip.config[16] = (uint8_t)(addr << 1);
    g_chip.config[86] = data_locked ? 0x00 : 0x55;
    g_chip.config[87] = config_locked ? 0x00 : 0x55;
    g_chip.config[96] = 0x53; /* KeyConfig[0]: P-256 private, PubInfo */
    g_chip.config[98] = 0x3C; /* KeyConfig[1]: not private */
    for (int s = 0; s < 16; s++) {
        memset(g_chip.pubkey[s], 0x40 + s, 64);
    }
}

static void check_invariants(void)
{
    CHECK(g_bad_writes == 0);
    CHECK(g_write_before_read == 0);
    CHECK(g_writes_to_junk == 0);
    CHECK(g_lock_depth == 0);
    CHECK(g_crit_depth == 0);
    /* Never anything but Info, Read, GenKey. */
    for (int op = 0; op < 256; op++) {
        if (op != 0x30 && op != 0x02 && op != 0x40) {
            CHECK(g_chip.cmd_count[op] == 0);
        }
    }
}

/* ------------------------------------------------------------- scenarios */

static void sc_tngtls(void)
{
    chip_default(0x35, true, true);
    memcpy(g_chip.otp, "KQp2ZkD8", 8);

    se_info_t info;
    se_get_info(&info);
    CHECK(!info.present && info.variant != NULL);

    CHECK(se_init() == ESP_OK);
    CHECK(g_ticks < WATCHDOG_TICKS);
    se_get_info(&info);
    CHECK(info.present);
    CHECK(info.i2c_addr == 0x35);
    CHECK(memcmp(info.revision, g_chip.rev, 4) == 0);
    CHECK(memcmp(info.serial, k_serial, 9) == 0);
    CHECK(info.config_locked && info.data_locked);
    CHECK(strcmp(info.variant, "TNGTLS") == 0);
    CHECK(g_chip.cmd_count[0x30] == 1);
    CHECK(g_chip.cmd_count[0x02] == 5); /* 4 config blocks + OTP block 0 */
    CHECK(g_chip.cmd_count[0x40] == 0);
    CHECK(!g_chip.awake && g_chip.sleeps == 1);
    CHECK(g_devs_live == 1);

    uint8_t pk[64];
    TickType_t t0 = g_ticks;
    CHECK(se_get_pubkey(0, pk) == ESP_OK);
    CHECK((TickType_t)(g_ticks - t0) < WATCHDOG_TICKS);
    CHECK(memcmp(pk, g_chip.pubkey[0], 64) == 0);
    CHECK(g_chip.cmd_count[0x40] == 1);
    CHECK(!g_chip.awake && g_chip.sleeps == 2);

    /* Slot 1 is not a private key: refused without talking to the chip. */
    memset(pk, 0xAA, sizeof(pk));
    CHECK(se_get_pubkey(1, pk) == ESP_ERR_NOT_SUPPORTED);
    CHECK(pk[0] == 0 && pk[63] == 0);
    CHECK(se_get_pubkey(16, pk) == ESP_ERR_INVALID_ARG);
    CHECK(se_get_pubkey(0, NULL) == ESP_ERR_INVALID_ARG);
    CHECK(g_chip.cmd_count[0x40] == 1);

    /* A second se_init() does nothing. */
    CHECK(se_init() == ESP_OK);
    CHECK(g_chip.cmd_count[0x30] == 1);
}

static void sc_blank(void)
{
    chip_default(0x60, false, false);
    CHECK(se_init() == ESP_OK);
    se_info_t info;
    se_get_info(&info);
    CHECK(info.present && info.i2c_addr == 0x60);
    CHECK(!info.config_locked && !info.data_locked);
    CHECK(strcmp(info.variant, "unprovisioned") == 0);
    CHECK(g_chip.cmd_count[0x02] == 4); /* no OTP read with the data zone unlocked */
    uint8_t pk[64];
    CHECK(se_get_pubkey(0, pk) == ESP_ERR_INVALID_STATE);
    CHECK(g_chip.cmd_count[0x40] == 0);
}

static void sc_none(void)
{
    memset(&g_chip, 0, sizeof(g_chip));
    se_info_t info;
    uint8_t pk[64];
    CHECK(se_get_pubkey(0, pk) == ESP_ERR_INVALID_STATE); /* before se_init */
    CHECK(se_init() == ESP_ERR_NOT_FOUND);
    se_get_info(&info);
    CHECK(!info.present && info.variant != NULL);
    CHECK(se_get_pubkey(0, pk) == ESP_ERR_INVALID_STATE);
    CHECK(g_devs_live == 0);
    CHECK(g_wake_pulses >= 4);
}

static void sc_junk(void)
{
    chip_default(0x60, true, true); /* OTP all zero: no Microchip code */
    g_junk_present = true;
    g_junk_addr = 0x36;
    CHECK(se_init() == ESP_OK);
    se_info_t info;
    se_get_info(&info);
    CHECK(info.present && info.i2c_addr == 0x60);
    CHECK(strcmp(info.variant, "unknown") == 0);
    CHECK(g_devs_live == 1); /* the junk device's handle was removed */
}

static void sc_awake_stale(void)
{
    chip_default(0x35, true, true);
    /* Already awake with an old 32-byte Read response in the buffer. */
    g_chip.awake = true;
    chip_set_out(&g_chip.config[0], 32);
    CHECK(se_init() == ESP_OK);
    se_info_t info;
    se_get_info(&info);
    CHECK(info.present && strcmp(info.variant, "TNGTLS") == 0); /* by address: OTP has no code */
}

static void sc_selftest(void)
{
    chip_default(0x35, true, true);
    g_chip.selftest_raw = true;
    CHECK(se_init() == ESP_ERR_INVALID_STATE);
    se_info_t info;
    se_get_info(&info);
    CHECK(info.present && info.i2c_addr == 0x35);
    CHECK(g_chip.cmd_count[0x30] == 0);
    CHECK(g_devs_live == 0);
}

static void sc_nobus(void)
{
    chip_default(0x35, true, true);
    g_bus_missing = true;
    CHECK(se_init() == ESP_ERR_INVALID_STATE);
    se_info_t info;
    se_get_info(&info);
    CHECK(!info.present);
}

static void sc_not608(void)
{
    chip_default(0x60, true, true);
    g_chip.rev[2] = 0x50; /* ATECC508A */
    CHECK(se_init() == ESP_ERR_NOT_SUPPORTED);
    se_info_t info;
    se_get_info(&info);
    CHECK(info.present && info.revision[2] == 0x50);
    CHECK(g_chip.cmd_count[0x02] == 0);
    CHECK(!g_chip.awake);
}

static void sc_slow_genkey(void)
{
    chip_default(0x35, true, true);
    g_chip.busy_genkey = 60; /* ~600 ms of busy polls at one tick each */
    CHECK(se_init() == ESP_OK);
    uint8_t pk[64];
    CHECK(se_get_pubkey(0, pk) == ESP_OK);
    CHECK(memcmp(pk, g_chip.pubkey[0], 64) == 0);
}

static void sc_disabled(void)
{
    se_info_t info;
    uint8_t pk[64];
    CHECK(se_init() == ESP_ERR_NOT_SUPPORTED);
    se_get_info(&info);
    CHECK(!info.present && info.variant != NULL);
    CHECK(se_get_pubkey(0, pk) == ESP_ERR_NOT_SUPPORTED);
    CHECK(g_wake_pulses == 0);
}

static const struct {
    const char *name;
    void (*fn)(void);
} k_scenarios[] = {
    { "tngtls", sc_tngtls },       { "blank", sc_blank },
    { "none", sc_none },           { "junk", sc_junk },
    { "awake_stale", sc_awake_stale }, { "selftest", sc_selftest },
    { "nobus", sc_nobus },         { "not608", sc_not608 },
    { "slow_genkey", sc_slow_genkey }, { "disabled", sc_disabled },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        for (size_t i = 0; i < sizeof(k_scenarios) / sizeof(k_scenarios[0]); i++) {
            printf("%s\n", k_scenarios[i].name);
        }
        return EXIT_SUCCESS;
    }
    for (size_t i = 0; i < sizeof(k_scenarios) / sizeof(k_scenarios[0]); i++) {
        if (strcmp(argv[1], k_scenarios[i].name) == 0) {
            k_scenarios[i].fn();
            check_invariants();
            printf("  %-12s %s\n", argv[1], g_fail ? "FAIL" : "ok");
            return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
        }
    }
    fprintf(stderr, "unknown scenario %s\n", argv[1]);
    return EXIT_FAILURE;
}
