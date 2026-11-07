/*
 * se_proto.c - ATECC608A I2C packet layer, read-only subset. Pure C99; see
 * se_proto.h. Built only with SMARTBIN_SE_ENABLE; host tests in test_host/.
 */
#include "config.h"

#if SMARTBIN_SE_ENABLE

#include "se_proto.h"

#include <string.h>

/* Config-zone offsets (cryptoauthlib calib_helpers.c / calib_device.h / calib_command.h). */
#define CFG_OFF_SN0_3        0u
#define CFG_OFF_REVNUM       4u
#define CFG_OFF_SN4_8        8u
#define CFG_OFF_I2C_ADDRESS  16u
#define CFG_OFF_CHIP_MODE    19u
#define CFG_OFF_LOCK_VALUE   86u
#define CFG_OFF_LOCK_CONFIG  87u
#define CFG_UNLOCKED         0x55u /* ATCA_UNLOCKED; anything else counts as locked */

#define CMD_COUNT_NO_DATA    7u    /* count + opcode + p1 + p2(2) + crc(2) */
#define CMD_TX_LEN           (1u + CMD_COUNT_NO_DATA)
#define CONFIG_BLOCKS        4u    /* 128 bytes / 32 */

/*
 * Pin the whitelist at compile time: an edit that turns Info into another
 * mode, Read onto another zone (OTP is 1, data is 2), or either opcode into
 * a different command stops the build. (C99-compatible static assertions.)
 */
typedef char se_assert_info_revision_only[(SE_INFO_MODE_REVISION == 0x00u) ? 1 : -1];
typedef char se_assert_read_config_zone_only[(SE_READ_ZONE_CONFIG == 0x00u) ? 1 : -1];
typedef char se_assert_read_32_bytes[(SE_READ_32_BYTES == 0x80u) ? 1 : -1];
typedef char se_assert_opcodes[(SE_OP_READ == 0x02u && SE_OP_INFO == 0x30u) ? 1 : -1];
typedef char se_assert_word_addresses[(SE_WA_RESET == 0x00u && SE_WA_SLEEP == 0x01u &&
                                       SE_WA_COMMAND == 0x03u) ? 1 : -1];

void se_crc16(const uint8_t *data, size_t len, uint8_t crc_le[2])
{
    /* Same algorithm as cryptoauthlib atCRC() (calib_command.c). */
    uint16_t crc = 0;
    for (size_t i = 0; i < len; i++) {
        for (uint8_t bit = 0x01u; bit != 0u; bit = (uint8_t)(bit << 1)) {
            uint8_t data_bit = (data[i] & bit) ? 1u : 0u;
            uint8_t crc_bit = (uint8_t)(crc >> 15);
            crc = (uint16_t)(crc << 1);
            if (data_bit != crc_bit) {
                crc ^= 0x8005u;
            }
        }
    }
    crc_le[0] = (uint8_t)(crc & 0xFFu);
    crc_le[1] = (uint8_t)(crc >> 8);
}

size_t se_cmd_rsp_data_len(se_cmd_t cmd)
{
    switch (cmd) {
    case SE_CMD_INFO_REVISION:     return 4u;
    case SE_CMD_READ_CONFIG_BLOCK: return SE_BLOCK_SIZE;
    default:                       return 0u;
    }
}

static bool crc_ok(const uint8_t *buf, size_t len)
{
    uint8_t crc[2];
    if (len < 3u) {
        return false;
    }
    se_crc16(buf, len - 2u, crc);
    return crc[0] == buf[len - 2u] && crc[1] == buf[len - 1u];
}

bool se_tx_is_permitted(const uint8_t *tx, size_t len)
{
    if (tx == NULL || len == 0u) {
        return false;
    }
    /* Bare word-address writes: reset the I/O address counter, or sleep. */
    if (len == 1u) {
        return tx[0] == SE_WA_RESET || tx[0] == SE_WA_SLEEP;
    }
    /* Command writes: always exactly 8 bytes, no data field. */
    if (len != CMD_TX_LEN || tx[0] != SE_WA_COMMAND || tx[1] != CMD_COUNT_NO_DATA) {
        return false;
    }
    if (!crc_ok(&tx[1], CMD_COUNT_NO_DATA)) {
        return false;
    }
    const uint8_t opcode = tx[2];
    const uint8_t p1 = tx[3];
    const uint16_t p2 = (uint16_t)(tx[4] | ((uint16_t)tx[5] << 8));

    switch (opcode) {
    case SE_OP_INFO:
        return p1 == SE_INFO_MODE_REVISION && p2 == 0u;
    case SE_OP_READ:
        return p1 == (SE_READ_32_BYTES | SE_READ_ZONE_CONFIG) && (p2 & 0x7u) == 0u &&
               (p2 >> 3) < CONFIG_BLOCKS;
    default:
        return false;
    }
}

size_t se_build_cmd(se_cmd_t cmd, uint16_t arg, uint8_t *out, size_t cap)
{
    uint8_t opcode;
    uint8_t p1;
    uint16_t p2;

    switch (cmd) {
    case SE_CMD_INFO_REVISION:
        if (arg != 0u) {
            return 0u;
        }
        opcode = SE_OP_INFO;
        p1 = SE_INFO_MODE_REVISION;
        p2 = 0u;
        break;
    case SE_CMD_READ_CONFIG_BLOCK:
        if (arg >= CONFIG_BLOCKS) {
            return 0u;
        }
        opcode = SE_OP_READ;
        p1 = SE_READ_32_BYTES | SE_READ_ZONE_CONFIG;
        p2 = (uint16_t)(arg << 3); /* block << 3 | word offset 0 (calib_get_addr) */
        break;
    default:
        return 0u;
    }

    if (out == NULL || cap < CMD_TX_LEN) {
        return 0u;
    }
    out[0] = SE_WA_COMMAND;
    out[1] = CMD_COUNT_NO_DATA;
    out[2] = opcode;
    out[3] = p1;
    out[4] = (uint8_t)(p2 & 0xFFu);
    out[5] = (uint8_t)(p2 >> 8);
    se_crc16(&out[1], CMD_COUNT_NO_DATA - 2u, &out[6]);

    if (!se_tx_is_permitted(out, CMD_TX_LEN)) {
        memset(out, 0, CMD_TX_LEN);
        return 0u;
    }
    return CMD_TX_LEN;
}

se_rsp_t se_check_response(const uint8_t *rsp, size_t len, size_t expected_data_len, uint8_t *status)
{
    if (rsp == NULL || len < SE_RSP_MIN || len > SE_RSP_MAX || rsp[0] != len) {
        return SE_RSP_BAD_LEN;
    }
    if (!crc_ok(rsp, len)) {
        return SE_RSP_BAD_CRC;
    }
    if (len == SE_RSP_MIN) {
        if (status != NULL) {
            *status = rsp[1];
        }
        return SE_RSP_STATUS;
    }
    if (len == expected_data_len + 3u) {
        return SE_RSP_DATA;
    }
    return SE_RSP_BAD_LEN;
}

void se_parse_config(const uint8_t cfg[SE_CONFIG_SIZE], se_config_t *out)
{
    memset(out, 0, sizeof(*out));
    memcpy(&out->serial[0], &cfg[CFG_OFF_SN0_3], 4u);
    memcpy(&out->serial[4], &cfg[CFG_OFF_SN4_8], 5u);
    memcpy(out->revnum, &cfg[CFG_OFF_REVNUM], 4u);
    out->i2c_address_byte = cfg[CFG_OFF_I2C_ADDRESS];
    out->chip_mode = cfg[CFG_OFF_CHIP_MODE];
    /* Same test as cryptoauthlib calib_is_locked(): locked unless 0x55. */
    out->config_locked = cfg[CFG_OFF_LOCK_CONFIG] != CFG_UNLOCKED;
    out->data_locked = cfg[CFG_OFF_LOCK_VALUE] != CFG_UNLOCKED;
}

bool se_serial_looks_valid(const uint8_t serial[9])
{
    return serial[0] == 0x01u && serial[1] == 0x23u && serial[8] == 0xEEu;
}

const char *se_guess_variant(uint8_t i2c_addr7, const se_config_t *cfg)
{
    if (cfg == NULL) {
        return "unknown";
    }
    if (!cfg->config_locked) {
        return "unprovisioned";
    }
    if (!cfg->data_locked) {
        return "unknown"; /* configured but not finished: someone's custom setup */
    }
    /* Both zones locked: go by the factory default addresses. */
    if (i2c_addr7 == 0x35u) {
        return "TNGTLS";
    }
    if (i2c_addr7 == 0x36u) {
        return "TFLXTLS";
    }
    return "unknown";
}

#endif /* SMARTBIN_SE_ENABLE */
