/*
 * Host tests for src/se_proto.c (pure C). Run: test_host/run.py
 * No hardware, no Arduino. Vectors whose origin is not our own code are
 * marked with their source.
 */
#include "se_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
static int g_checks;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
                    #cond);                                                  \
        }                                                                    \
    } while (0)

static void test_crc_vectors(void)
{
    uint8_t crc[2];

    /* cryptoauthlib hal_check_wake(): wake reply 04 11 33 43. */
    const uint8_t wake[] = { 0x04, 0x11 };
    se_crc16(wake, sizeof(wake), crc);
    CHECK(crc[0] == 0x33 && crc[1] == 0x43);

    /*
     * cryptoauthlib hal_check_wake() hard-codes the self-test failure reply
     * as 04 07 C4 40, but its own atCRC() (which se_crc16 ports, and which
     * reproduces the wake reply above) gives 40 C2 for 04 07. Which one a
     * real chip sends is unresolved without hardware, so se.cpp accepts
     * both. This check pins our side of the discrepancy.
     */
    const uint8_t selftest[] = { 0x04, 0x07 };
    se_crc16(selftest, sizeof(selftest), crc);
    CHECK(crc[0] == 0x40 && crc[1] == 0xC2);

    /* Empty input: register stays 0. */
    se_crc16(wake, 0, crc);
    CHECK(crc[0] == 0 && crc[1] == 0);
}

/* Independent formulation: reflect each input byte, then plain MSB-first CRC-16/0x8005. */
static uint16_t crc_reference(const uint8_t *d, size_t n)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 8; j++) {
            if (d[i] & (1u << j)) {
                b |= (uint8_t)(0x80u >> j);
            }
        }
        crc ^= (uint16_t)((uint16_t)b << 8);
        for (int j = 0; j < 8; j++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void test_crc_matches_reference(void)
{
    uint8_t buf[80];
    unsigned seed = 12345u;
    for (int round = 0; round < 500; round++) {
        size_t n = (size_t)(round % (int)sizeof(buf));
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            buf[i] = (uint8_t)(seed >> 16);
        }
        uint8_t crc[2];
        se_crc16(buf, n, crc);
        uint16_t ref = crc_reference(buf, n);
        CHECK(crc[0] == (uint8_t)(ref & 0xFF) && crc[1] == (uint8_t)(ref >> 8));
    }
}

static void test_build_exact_bytes(void)
{
    uint8_t tx[SE_TX_MAX];
    size_t n;

    n = se_build_cmd(SE_CMD_INFO_REVISION, 0, tx, sizeof(tx));
    CHECK(n == 8);
    CHECK(tx[0] == 0x03 && tx[1] == 0x07 && tx[2] == 0x30 && tx[3] == 0x00 && tx[4] == 0x00 && tx[5] == 0x00);
    /* Info(Revision) packet as commonly quoted for ATECCx08: 07 30 00 00 00 03 5D. */
    CHECK(tx[6] == 0x03 && tx[7] == 0x5D);

    n = se_build_cmd(SE_CMD_READ_CONFIG_BLOCK, 2, tx, sizeof(tx));
    CHECK(n == 8);
    CHECK(tx[2] == 0x02 && tx[3] == 0x80 && tx[4] == 0x10 && tx[5] == 0x00);

    n = se_build_cmd(SE_CMD_READ_CONFIG_BLOCK, 3, tx, sizeof(tx));
    CHECK(n == 8 && tx[4] == 0x18 && tx[5] == 0x00);

    /* Every built packet carries a CRC the reference accepts. */
    uint16_t ref = crc_reference(&tx[1], 5);
    CHECK(tx[6] == (uint8_t)(ref & 0xFF) && tx[7] == (uint8_t)(ref >> 8));
}

static void test_build_rejects(void)
{
    uint8_t tx[SE_TX_MAX];
    CHECK(se_build_cmd(SE_CMD_READ_CONFIG_BLOCK, 4, tx, sizeof(tx)) == 0);
    CHECK(se_build_cmd(SE_CMD_READ_CONFIG_BLOCK, 0xFFFF, tx, sizeof(tx)) == 0);
    CHECK(se_build_cmd(SE_CMD_INFO_REVISION, 1, tx, sizeof(tx)) == 0);
    CHECK(se_build_cmd(SE_CMD_COUNT_, 0, tx, sizeof(tx)) == 0);
    CHECK(se_build_cmd((se_cmd_t)99, 0, tx, sizeof(tx)) == 0);
    CHECK(se_build_cmd(SE_CMD_INFO_REVISION, 0, tx, 7) == 0);
    CHECK(se_build_cmd(SE_CMD_INFO_REVISION, 0, NULL, 8) == 0);
}

/*
 * The hard rule, exhaustively: every write the builder can produce, for
 * every command and every 16-bit argument, is one of the permitted
 * read-only commands, and never uses another opcode or mode.
 */
static void test_builder_closed_set(void)
{
    unsigned built = 0;
    for (int c = 0; c < (int)SE_CMD_COUNT_ + 3; c++) {
        for (uint32_t arg = 0; arg <= 0xFFFFu; arg++) {
            uint8_t tx[SE_TX_MAX];
            size_t n = se_build_cmd((se_cmd_t)c, (uint16_t)arg, tx, sizeof(tx));
            if (n == 0) {
                continue;
            }
            built++;
            CHECK(n == 8);
            CHECK(se_tx_is_permitted(tx, n));
            CHECK(tx[2] == 0x02 || tx[2] == 0x30); /* Read or Info, nothing else */
            if (tx[2] == 0x30) {
                CHECK(tx[3] == 0x00); /* Info mode Revision only */
            }
            if (tx[2] == 0x02) {
                CHECK(tx[3] == 0x80); /* 32 bytes of the config zone; never OTP or data */
            }
        }
    }
    /* 1 Info + 4 config blocks. */
    CHECK(built == 1 + 4);
}

static void make_cmd(uint8_t tx[8], uint8_t opcode, uint8_t p1, uint16_t p2)
{
    tx[0] = 0x03;
    tx[1] = 0x07;
    tx[2] = opcode;
    tx[3] = p1;
    tx[4] = (uint8_t)(p2 & 0xFF);
    tx[5] = (uint8_t)(p2 >> 8);
    se_crc16(&tx[1], 5, &tx[6]);
}

static void test_permitted_rejects_writes(void)
{
    uint8_t tx[8];
    /* Write (0x12), Lock (0x17), GenKey private (0x40/0x04) and public
     * (0x40/0x00), Random (0x1B), Nonce (0x16), Sign (0x41), UpdateExtra
     * (0x20), Info GPIO/latch modes. */
    make_cmd(tx, 0x12, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x17, 0x80, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x40, 0x04, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x40, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x1B, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x16, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x41, 0x80, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x20, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x30, 0x03, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x30, 0x04, 0x0002); CHECK(!se_tx_is_permitted(tx, 8));
    /* Reads of the OTP (zone 1) and data (zone 2) zones, and 4-byte reads,
     * are not in the set either. */
    make_cmd(tx, 0x02, 0x81, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x02, 0x82, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x02, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 8));
    /* Out-of-range block, and a non-zero word offset. */
    make_cmd(tx, 0x02, 0x80, 4u << 3); CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x02, 0x80, 0x0001); CHECK(!se_tx_is_permitted(tx, 8));
    /* Info Revision with a non-zero param2. */
    make_cmd(tx, 0x30, 0x00, 0x0001); CHECK(!se_tx_is_permitted(tx, 8));
    /* Permitted forms built by hand pass. */
    make_cmd(tx, 0x02, 0x80, 3u << 3); CHECK(se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x30, 0x00, 0x0000); CHECK(se_tx_is_permitted(tx, 8));
    /* Corrupt CRC. */
    make_cmd(tx, 0x30, 0x00, 0x0000); tx[7] ^= 1; CHECK(!se_tx_is_permitted(tx, 8));
    /* Wrong count byte / word address / length. */
    make_cmd(tx, 0x30, 0x00, 0x0000); tx[1] = 0x08; CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x30, 0x00, 0x0000); tx[0] = 0x02; CHECK(!se_tx_is_permitted(tx, 8));
    make_cmd(tx, 0x30, 0x00, 0x0000); CHECK(!se_tx_is_permitted(tx, 7));
    /* Bare word addresses: reset and sleep yes; idle and command no. */
    const uint8_t wa_reset = 0x00, wa_sleep = 0x01, wa_idle = 0x02, wa_cmd = 0x03;
    CHECK(se_tx_is_permitted(&wa_reset, 1));
    CHECK(se_tx_is_permitted(&wa_sleep, 1));
    CHECK(!se_tx_is_permitted(&wa_idle, 1));
    CHECK(!se_tx_is_permitted(&wa_cmd, 1));
    CHECK(!se_tx_is_permitted(NULL, 1));
    CHECK(!se_tx_is_permitted(&wa_reset, 0));
}

static void make_rsp(uint8_t *rsp, const uint8_t *data, size_t n)
{
    rsp[0] = (uint8_t)(n + 3);
    memcpy(&rsp[1], data, n);
    se_crc16(rsp, n + 1, &rsp[n + 1]);
}

static void test_check_response(void)
{
    uint8_t status = 0xAA;
    const uint8_t wake[] = { 0x04, 0x11, 0x33, 0x43 };
    CHECK(se_check_response(wake, 4, 4, &status) == SE_RSP_STATUS && status == 0x11);

    uint8_t rsp[SE_RSP_MAX];
    const uint8_t rev[4] = { 0x00, 0x00, 0x60, 0x03 };
    make_rsp(rsp, rev, 4);
    CHECK(rsp[0] == 7);
    CHECK(se_check_response(rsp, 7, se_cmd_rsp_data_len(SE_CMD_INFO_REVISION), NULL) == SE_RSP_DATA);

    uint8_t block[32];
    for (int i = 0; i < 32; i++) {
        block[i] = (uint8_t)i;
    }
    make_rsp(rsp, block, 32);
    CHECK(se_check_response(rsp, 35, 32, NULL) == SE_RSP_DATA);
    /* Right CRC, wrong size for the command. */
    CHECK(se_check_response(rsp, 35, 64, NULL) == SE_RSP_BAD_LEN);
    /* Count byte disagrees with the length read. */
    CHECK(se_check_response(rsp, 34, 32, NULL) == SE_RSP_BAD_LEN);
    /* Bit flip. */
    rsp[10] ^= 0x80;
    CHECK(se_check_response(rsp, 35, 32, NULL) == SE_RSP_BAD_CRC);

    /* Status packet from an error, e.g. execution error 0x0F. */
    const uint8_t err[1] = { 0x0F };
    make_rsp(rsp, err, 1);
    CHECK(se_check_response(rsp, 4, 32, &status) == SE_RSP_STATUS && status == 0x0F);

    /* Bus pulled high / nothing there. */
    uint8_t ff[8];
    memset(ff, 0xFF, sizeof(ff));
    CHECK(se_check_response(ff, 8, 4, NULL) == SE_RSP_BAD_LEN);
    CHECK(se_check_response(NULL, 4, 4, NULL) == SE_RSP_BAD_LEN);
    CHECK(se_check_response(wake, 3, 4, NULL) == SE_RSP_BAD_LEN);
}

/* A synthetic config zone (not a dump from a real chip). */
static void fill_config(uint8_t cfg[128], uint8_t lock_value, uint8_t lock_config)
{
    memset(cfg, 0, 128);
    const uint8_t sn03[4] = { 0x01, 0x23, 0xAB, 0xCD };
    const uint8_t rev[4] = { 0x00, 0x00, 0x60, 0x03 };
    const uint8_t sn48[5] = { 0x11, 0x22, 0x33, 0x44, 0xEE };
    memcpy(&cfg[0], sn03, 4);
    memcpy(&cfg[4], rev, 4);
    memcpy(&cfg[8], sn48, 5);
    cfg[16] = 0x6A;
    cfg[19] = 0x01;
    cfg[86] = lock_value;
    cfg[87] = lock_config;
}

static void test_parse_config(void)
{
    uint8_t raw[128];
    se_config_t c;

    fill_config(raw, 0x00, 0x00);
    se_parse_config(raw, &c);
    const uint8_t sn[9] = { 0x01, 0x23, 0xAB, 0xCD, 0x11, 0x22, 0x33, 0x44, 0xEE };
    CHECK(memcmp(c.serial, sn, 9) == 0);
    CHECK(se_serial_looks_valid(c.serial));
    CHECK(c.revnum[2] == 0x60 && c.revnum[3] == 0x03);
    CHECK(c.i2c_address_byte == 0x6A);
    CHECK(c.chip_mode == 0x01);
    CHECK(c.config_locked && c.data_locked);

    fill_config(raw, 0x55, 0x55);
    se_parse_config(raw, &c);
    CHECK(!c.config_locked && !c.data_locked);

    fill_config(raw, 0x55, 0x00);
    se_parse_config(raw, &c);
    CHECK(c.config_locked && !c.data_locked);

    /* Anything but 0x55 counts as locked, as in cryptoauthlib. */
    fill_config(raw, 0x12, 0x34);
    se_parse_config(raw, &c);
    CHECK(c.config_locked && c.data_locked);

    raw[0] = 0x02;
    se_parse_config(raw, &c);
    CHECK(!se_serial_looks_valid(c.serial));
}

static void test_variant(void)
{
    uint8_t raw[128];
    se_config_t c;

    fill_config(raw, 0x55, 0x55);
    se_parse_config(raw, &c);
    CHECK(strcmp(se_guess_variant(0x60, &c), "unprovisioned") == 0);
    CHECK(strcmp(se_guess_variant(0x35, &c), "unprovisioned") == 0);

    fill_config(raw, 0x55, 0x00);
    se_parse_config(raw, &c);
    CHECK(strcmp(se_guess_variant(0x35, &c), "unknown") == 0);

    fill_config(raw, 0x00, 0x00);
    se_parse_config(raw, &c);
    CHECK(strcmp(se_guess_variant(0x35, &c), "TNGTLS") == 0);
    CHECK(strcmp(se_guess_variant(0x36, &c), "TFLXTLS") == 0);
    CHECK(strcmp(se_guess_variant(0x60, &c), "unknown") == 0);
    CHECK(strcmp(se_guess_variant(0x38, &c), "unknown") == 0);

    CHECK(strcmp(se_guess_variant(0x35, NULL), "unknown") == 0);
}

int main(void)
{
    test_crc_vectors();
    test_crc_matches_reference();
    test_build_exact_bytes();
    test_build_rejects();
    test_builder_closed_set();
    test_permitted_rejects_writes();
    test_check_response();
    test_parse_config();
    test_variant();

    printf("se_proto host tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
