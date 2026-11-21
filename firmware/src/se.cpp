/*
 * se.cpp - read-only ATECC608A probe on the shared I2C bus (se.h).
 *
 * What goes on the wire (sources and the complete list in docs/security.md):
 *   - wake pulse: an address-only write to 0x00
 *   - presence and busy polls: address-only writes to the chip address
 *   - reads of response packets
 *   - writes, all through seWrite() and checked by se_tx_is_permitted():
 *     word address Reset (0x00) and Sleep (0x01), Info(Revision), and Read
 *     of config-zone blocks 0..3
 * Nothing is written to a probed address until it has answered with a
 * CRC-valid CryptoAuth packet. Untested on hardware.
 */
#include "config.h"

#if SMARTBIN_SE_ENABLE

#include <Arduino.h>
#include <Wire.h>
#include <string.h>

#include "se.h"
#include "se_proto.h"

static_assert(SMARTBIN_I2C_FREQ_HZ <= 100000,
              "the ATECC608A wake pulse (address 0x00) needs SCL <= 100 kHz to hold SDA low > 60 us");
static_assert(SMARTBIN_SE_I2C_ADDR == 0 || (SMARTBIN_SE_I2C_ADDR >= 0x08 && SMARTBIN_SE_I2C_ADDR <= 0x77),
              "SMARTBIN_SE_I2C_ADDR must be 0 (auto-probe) or a 7-bit address 0x08-0x77");

namespace {

SeInfo s_info = { false, 0, {}, {}, false, false, "unknown" };
uint8_t s_addr; /* set only once a chip has answered like an ATECC */

/* The only code that writes bytes to the chip. */
bool seWrite(const uint8_t *tx, size_t len)
{
    if (!se_tx_is_permitted(tx, len)) {
        Serial.println("se: refusing a write outside the read-only command set");
        return false;
    }
    Wire.beginTransmission(s_addr);
    Wire.write(tx, len);
    return Wire.endTransmission() == 0;
}

/* Address-only write: ACK means present, awake and not busy. */
bool acks(uint8_t addr)
{
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

/* Address byte 0x00 holds SDA low for 8 bit times (80 us at 100 kHz, above
 * the 60 us tWLO); then wait tWHI (1500 us, cryptoauthlib's wake_delay).
 * Nothing is expected to ACK. */
void wake()
{
    acks(0x00);
    delayMicroseconds(1500);
}

/* Wake addr; give the power-on self test 25 ms if it does not ACK at once. */
bool wakeAndAck(uint8_t addr)
{
    wake();
    if (acks(addr)) {
        return true;
    }
    delay(25);
    return acks(addr);
}

/* Read one response packet: the first bytes, then the rest as the count byte
 * says (the chip continues from its I/O address counter). */
bool readPacket(uint8_t addr, size_t first, uint8_t *rsp, size_t *len)
{
    if (Wire.requestFrom(addr, (uint8_t)first) != first) {
        return false;
    }
    for (size_t i = 0; i < first; i++) {
        rsp[i] = (uint8_t)Wire.read();
    }
    const size_t count = rsp[0];
    if (count < SE_RSP_MIN || count > SE_RSP_MAX || count < first) {
        return false;
    }
    if (count > first) {
        if (Wire.requestFrom(addr, (uint8_t)(count - first)) != count - first) {
            return false;
        }
        for (size_t i = first; i < count; i++) {
            rsp[i] = (uint8_t)Wire.read();
        }
    }
    *len = count;
    return true;
}

/* Send one command in an open session and fetch its data. */
bool exec(se_cmd_t cmd, uint16_t arg, uint8_t *data)
{
    uint8_t tx[SE_TX_MAX];
    const size_t txlen = se_build_cmd(cmd, arg, tx, sizeof(tx));
    const size_t want = se_cmd_rsp_data_len(cmd);
    if (txlen == 0) {
        return false;
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        if (attempt > 0) {
            wakeAndAck(s_addr); /* the watchdog may have put it back to sleep */
        }
        if (!seWrite(tx, txlen)) {
            continue;
        }
        /* Info and Read take at most 5 ms (cryptoauthlib's 608 table); poll
         * until the chip ACKs again, with headroom. */
        delay(1);
        const uint32_t start = millis();
        bool done;
        while (!(done = acks(s_addr)) && millis() - start < 50) {
            delay(2);
        }
        uint8_t rsp[SE_RSP_MAX];
        size_t len = 0;
        const uint8_t reset = SE_WA_RESET;
        if (!done || !seWrite(&reset, 1) || !readPacket(s_addr, 1, rsp, &len)) {
            continue;
        }
        uint8_t status = 0;
        switch (se_check_response(rsp, len, want, &status)) {
        case SE_RSP_DATA:
            memcpy(data, &rsp[1], want);
            return true;
        case SE_RSP_STATUS:
            if (status == SE_STATUS_COMM_ERROR || status == SE_STATUS_WAKE_OK) {
                continue; /* the packet did not arrive intact: send it again */
            }
            Serial.printf("se: command %d: chip status 0x%02x\n", (int)cmd, status);
            return false;
        default:
            continue;
        }
    }
    return false;
}

/* -1 when nothing at addr answers like an ATECC; otherwise the status byte
 * of its wake reply. Wakes, polls and reads; writes nothing to addr. */
int identify(uint8_t addr)
{
    /* cryptoauthlib's literal self-test failure reply; see docs/security.md §4. */
    static const uint8_t kSelfTestFail[SE_RSP_MIN] = { 0x04, 0x07, 0xC4, 0x40 };
    uint8_t rsp[SE_RSP_MAX];
    size_t len = 0;
    if (!wakeAndAck(addr) || !readPacket(addr, SE_RSP_MIN, rsp, &len)) {
        return -1;
    }
    if (len == SE_RSP_MIN && memcmp(rsp, kSelfTestFail, SE_RSP_MIN) == 0) {
        return SE_STATUS_SELFTEST_FAIL;
    }
    uint8_t status = 0;
    switch (se_check_response(rsp, len, len - 3, &status)) {
    case SE_RSP_STATUS:
        return status; /* normally 0x11, the wake reply */
    case SE_RSP_DATA:
        return SE_STATUS_SUCCESS; /* a stale response: it was already awake */
    default:
        return -1; /* something ACKed, but not like an ATECC */
    }
}

void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02X", b[i]);
    }
}

/* With the chip at s_addr awake: Info, then the whole config zone. What was
 * read before a failure stays in s_info, as it is. */
void readIdentity()
{
    char rev[9];
    char sn[19];
    uint8_t cfg[SE_CONFIG_SIZE];
    se_config_t c;

    if (!exec(SE_CMD_INFO_REVISION, 0, s_info.revision)) {
        Serial.printf("se: Info at 0x%02x failed\n", s_addr);
        return;
    }
    hex(s_info.revision, 4, rev);
    if (s_info.revision[2] != SE_REV_FAMILY_ATECC608) {
        Serial.printf("se: device at 0x%02x has revision %s, not an ATECC608; reading nothing more\n",
                      s_addr, rev);
        return;
    }
    for (uint16_t b = 0; b < SE_CONFIG_SIZE / SE_BLOCK_SIZE; b++) {
        if (!exec(SE_CMD_READ_CONFIG_BLOCK, b, &cfg[b * SE_BLOCK_SIZE])) {
            Serial.printf("se: reading config block %u failed\n", b);
            return;
        }
    }
    se_parse_config(cfg, &c);
    memcpy(s_info.serial, c.serial, sizeof(s_info.serial));
    s_info.config_locked = c.config_locked;
    s_info.data_locked = c.data_locked;
    s_info.variant = se_guess_variant(s_addr, &c);

    hex(s_info.serial, 9, sn);
    Serial.printf("se: ATECC608 at 0x%02x: revision %s, serial %s, config %s, data %s, "
                  "I2C_Address byte 0x%02x, ChipMode 0x%02x, variant %s (a guess)\n",
                  s_addr, rev, sn, c.config_locked ? "locked" : "unlocked",
                  c.data_locked ? "locked" : "unlocked", c.i2c_address_byte, c.chip_mode,
                  s_info.variant);
    if (!se_serial_looks_valid(s_info.serial)) {
        Serial.println("se: serial number lacks the fixed 01 23 .. EE bytes");
    }
}

} // namespace

void seProbe()
{
#if SMARTBIN_SE_I2C_ADDR
    static const uint8_t addrs[] = { SMARTBIN_SE_I2C_ADDR };
#else
    /* Trust&GO, TrustFLEX, blank/TrustCUSTOM, TrustMANAGER (docs/security.md §2). */
    static const uint8_t addrs[] = { 0x35, 0x36, 0x60, 0x38 };
#endif
    int status = -1;
    for (uint8_t addr : addrs) {
        status = identify(addr);
        if (status >= 0) {
            s_addr = addr;
            break;
        }
    }
    if (status < 0) {
        Serial.println("se: no ATECC608A answered on the I2C bus");
        return;
    }
    s_info.present = true;
    s_info.i2c_addr = s_addr;
    if (status == SE_STATUS_SELFTEST_FAIL) {
        Serial.printf("se: chip at 0x%02x reports a self-test failure\n", s_addr);
    } else {
        readIdentity();
    }
    const uint8_t sleep = SE_WA_SLEEP;
    if (!seWrite(&sleep, 1)) {
        Serial.println("se: sleep not acknowledged; the chip's watchdog will put it to sleep");
    }
}

bool seSigningInit()
{
    const SeInfo &info = seInfo();

    // The chip must have been successfully detected.
    if (!info.present) {
        Serial.println("se: signing init failed: chip not present");
        return false;
    }

    // Only support the ATECC608 family.
    if (info.revision[2] != SE_REV_FAMILY_ATECC608) {
        Serial.println("se: signing init failed: unsupported device");
        return false;
    }

    // Signing requires a locked configuration.
    if (!info.config_locked) {
        Serial.println("se: signing init failed: config zone is unlocked");
        return false;
    }

    // A valid device identity should be available.
    if (!se_serial_looks_valid(info.serial)) {
        Serial.println("se: signing init failed: invalid serial number");
        return false;
    }

    Serial.printf(
        "se: signing initialization checks passed "
        "(address 0x%02x, variant %s)\n",
        info.i2c_addr,
        info.variant
    );

    return true;
}

const SeInfo &seInfo()
{
    return s_info;
}

#endif /* SMARTBIN_SE_ENABLE */
