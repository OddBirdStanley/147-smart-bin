/*
 * se_proto.h - ATECC608A I2C packet layer, read-only subset.
 *
 * Pure C with no Arduino or ESP-IDF headers, so test_host/ builds it with gcc
 * on a PC.
 *
 * The packet builder accepts a closed set of commands (se_cmd_t): Info
 * (Revision) and Read of a 32-byte config-zone block. Opcode and mode bytes
 * are constants inside se_proto.c; callers pass only a block number. That is
 * how the firmware keeps rule D6 (docs/security.md): there is no way to ask
 * it for Write, Lock, GenKey, Random, Nonce, UpdateExtra or anything else.
 *
 * Packet format, opcodes, modes, CRC and config-zone offsets follow
 * Microchip cryptoauthlib v3.7.9 (as vendored in espressif/esp-cryptoauthlib
 * 3.7.9~2); file references are in docs/security.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* I2C word-address byte: the first byte of every write to the chip. */
#define SE_WA_RESET    0x00u /* reset the I/O buffer address counter */
#define SE_WA_SLEEP    0x01u /* enter sleep; volatile state is lost */
#define SE_WA_COMMAND  0x03u /* a command packet follows */

/* The only opcodes and modes se_build_cmd() can emit. */
#define SE_OP_READ              0x02u
#define SE_OP_INFO              0x30u
#define SE_INFO_MODE_REVISION   0x00u
#define SE_READ_ZONE_CONFIG     0x00u
#define SE_READ_32_BYTES        0x80u

/* Status bytes in a 4-byte status packet. */
#define SE_STATUS_SUCCESS       0x00u
#define SE_STATUS_SELFTEST_FAIL 0x07u
#define SE_STATUS_EXEC_ERROR    0x0Fu
#define SE_STATUS_WAKE_OK       0x11u
#define SE_STATUS_COMM_ERROR    0xFFu /* the chip saw a bad CRC */

#define SE_CONFIG_SIZE          128u
#define SE_BLOCK_SIZE           32u
#define SE_RSP_MIN              4u  /* count + status + CRC16 */
#define SE_RSP_MAX              75u /* largest 608 response (cryptoauthlib ATCA_RSP_SIZE_MAX) */
#define SE_TX_MAX               8u  /* word address + 7-byte packet */

/* Revision byte 2 that cryptoauthlib maps to ATECC608 (calib_get_devicetype). */
#define SE_REV_FAMILY_ATECC608  0x60u

typedef enum {
    SE_CMD_INFO_REVISION,     /* arg must be 0 */
    SE_CMD_READ_CONFIG_BLOCK, /* arg = config block 0..3 (32 bytes each) */
    SE_CMD_COUNT_
} se_cmd_t;

typedef enum {
    SE_RSP_DATA,    /* CRC ok, carries the expected number of data bytes */
    SE_RSP_STATUS,  /* CRC ok, 4-byte status packet; see *status */
    SE_RSP_BAD_LEN, /* count byte inconsistent with the buffer or command */
    SE_RSP_BAD_CRC,
} se_rsp_t;

/* Parsed configuration zone: SN 0..3 and 8..12, RevNum 4..7, I2C_Address 16,
 * ChipMode 19, LockValue 86, LockConfig 87. */
typedef struct {
    uint8_t serial[9];
    uint8_t revnum[4];
    uint8_t i2c_address_byte; /* 8-bit form, as stored in the chip */
    uint8_t chip_mode;
    bool config_locked;       /* LockConfig != 0x55 */
    bool data_locked;         /* LockValue != 0x55 */
} se_config_t;

/* CRC-16 used by the chip (poly 0x8005, init 0, input LSB first); crc_le[0] is the low byte. */
void se_crc16(const uint8_t *data, size_t len, uint8_t crc_le[2]);

/*
 * Build the complete I2C write for cmd: SE_WA_COMMAND, count, opcode,
 * param1, param2 (LE), CRC (LE). Returns the number of bytes written to out,
 * or 0 when arg is out of range, cmd is unknown, or cap is too small.
 */
size_t se_build_cmd(se_cmd_t cmd, uint16_t arg, uint8_t *out, size_t cap);

/* Number of data bytes a successful response to cmd carries. */
size_t se_cmd_rsp_data_len(se_cmd_t cmd);

/*
 * True when tx is one of the permitted writes: a command built by
 * se_build_cmd(), or a bare word address Reset or Sleep. The firmware sends
 * nothing to the chip that fails this check; the host test checks every
 * output the builder can produce.
 */
bool se_tx_is_permitted(const uint8_t *tx, size_t len);

/*
 * Validate a response packet rsp[0..len-1] (rsp[0] is the count byte).
 * expected_data_len is se_cmd_rsp_data_len(cmd). On SE_RSP_STATUS, *status
 * receives the status byte (status may be NULL).
 */
se_rsp_t se_check_response(const uint8_t *rsp, size_t len, size_t expected_data_len, uint8_t *status);

/* Decode a 128-byte configuration zone image. */
void se_parse_config(const uint8_t cfg[SE_CONFIG_SIZE], se_config_t *out);

/* SN[0..1] == 01 23 and SN[8] == EE (fixed bytes per the public ATECC508A datasheet). */
bool se_serial_looks_valid(const uint8_t serial[9]);

/*
 * Best-guess variant from the lock state and the address the chip answered
 * on (docs/security.md, "Variant heuristic"): "TNGTLS", "TFLXTLS",
 * "unprovisioned" or "unknown"; never NULL.
 */
const char *se_guess_variant(uint8_t i2c_addr7, const se_config_t *cfg);

#ifdef __cplusplus
}
#endif
