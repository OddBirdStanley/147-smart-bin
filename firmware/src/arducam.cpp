/*
 * arducam.cpp - ArduCAM Mini 2MP Plus: an OV2640 behind an ArduChip FIFO
 * controller (camera.h).
 *
 *   SPI  ArduChip: test register, capture control, FIFO length, burst read.
 *   I2C  OV2640 over SCCB at 7-bit 0x30, set up with Arducam's own tables
 *        for this module (PICO_SPI_CAM, vendored unmodified in third_party/,
 *        0BSD-style licence; owner approval Q12, 2026-11-04).
 *
 * The ArduChip register map comes from Arducam's libraries (see
 * third_party/THIRD_PARTY.md). Ported from the ESP-IDF driver at tag
 * esp-idf-final with the same register sequence. Untested on hardware.
 */
#include "config.h"

#if !SMARTBIN_TESTPATTERN

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <string.h>

#include <algorithm>

#include "arducam-pico-spi-cam/ov2640_regs.h"
#include "camera.h"

const char *const kCameraModel = "Arducam Mini 2MP Plus (OV2640)";

namespace {

/* ArduChip registers. */
constexpr uint8_t kWriteBit = 0x80;
constexpr uint8_t kRegTest = 0x00;
constexpr uint8_t kRegFifoCtrl = 0x04;
constexpr uint8_t kFifoClear = 0x01; /* clears the capture-done flag */
constexpr uint8_t kFifoStart = 0x02;
constexpr uint8_t kRegReset = 0x07;  /* 0x80 holds the controller in reset */
constexpr uint8_t kRegTrig = 0x41;
constexpr uint8_t kTrigCapDone = 0x08;
constexpr uint8_t kRegFifoSize = 0x42; /* 23 bits in 0x42..0x44 */
constexpr uint8_t kBurstRead = 0x3C;
constexpr uint32_t kFifoMax = 0x7FFFFF; /* 8 MiB FIFO: a full count is garbage */

/* OV2640. Register 0xFF selects the bank for all the others. */
constexpr uint8_t kSccbAddr = 0x30;
constexpr uint8_t kBankSel = 0xFF;
constexpr uint8_t kBankDsp = 0x00;
constexpr uint8_t kBankSensor = 0x01;
constexpr uint8_t kCom7 = 0x12;  /* sensor bank; 0x80 = soft reset */
constexpr uint8_t kCom10 = 0x15; /* sensor bank: sync polarities */
constexpr uint8_t kPid = 0x0A;   /* sensor bank: 0x26 */
constexpr uint8_t kVer = 0x0B;   /* sensor bank: 0x41 or 0x42 */
constexpr uint8_t kQs = 0x44;    /* DSP bank: JPEG quantiser scale */

/* FF D8 must start within this many bytes: upstream examples disagree on
 * whether a dummy byte comes first, so we search. */
constexpr size_t kSoiWindow = 16;
constexpr size_t kChunk = 4096;
constexpr size_t kNone = SIZE_MAX;

#if SMARTBIN_FRAME_WIDTH == 320
const sensor_reg *const kSizeTable = OV2640_320x240_JPEG;
#elif SMARTBIN_FRAME_WIDTH == 640
const sensor_reg *const kSizeTable = OV2640_640x480_JPEG;
#elif SMARTBIN_FRAME_WIDTH == 800
const sensor_reg *const kSizeTable = OV2640_800x600_JPEG;
#elif SMARTBIN_FRAME_WIDTH == 1600
const sensor_reg *const kSizeTable = OV2640_1600x1200_JPEG;
#else
#error "SMARTBIN_FRAME_WIDTH must be 320, 640, 800 or 1600"
#endif

static_assert(SMARTBIN_FRAME_BUF_SIZE % 4 == 0, "SMARTBIN_FRAME_BUF_SIZE must be a multiple of 4");
static_assert(SMARTBIN_JPEG_QUALITY >= 0 && SMARTBIN_JPEG_QUALITY <= 63,
              "SMARTBIN_JPEG_QUALITY is the OV2640 QS register, 0-63");

const SPISettings kSpi(SMARTBIN_SPI_CLOCK_HZ, MSBFIRST, SPI_MODE0);

/* ---- ArduChip over SPI: CS low, (addr | 0x80) value / addr -> value ---- */

void select(bool on)
{
    if (on) {
        SPI.beginTransaction(kSpi);
        digitalWrite(SMARTBIN_PIN_CAM_CS, LOW);
    } else {
        digitalWrite(SMARTBIN_PIN_CAM_CS, HIGH);
        SPI.endTransaction();
    }
}

void writeReg(uint8_t addr, uint8_t val)
{
    select(true);
    SPI.transfer(addr | kWriteBit);
    SPI.transfer(val);
    select(false);
}

uint8_t readReg(uint8_t addr)
{
    select(true);
    SPI.transfer(addr & ~kWriteBit);
    const uint8_t val = SPI.transfer(0x00);
    select(false);
    return val;
}

/* ---- OV2640 over SCCB --------------------------------------------------- */

bool sccbWrite(uint8_t reg, uint8_t val)
{
    Wire.beginTransmission(kSccbAddr);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

/* SCCB has no repeated start, so the read is its own transaction after a STOP. */
bool sccbRead(uint8_t reg, uint8_t *val)
{
    Wire.beginTransmission(kSccbAddr);
    Wire.write(reg);
    if (Wire.endTransmission() != 0 || Wire.requestFrom(kSccbAddr, (uint8_t)1) != 1) {
        return false;
    }
    *val = (uint8_t)Wire.read();
    return true;
}

bool ovWrite(uint8_t bank, uint8_t reg, uint8_t val)
{
    return sccbWrite(kBankSel, bank) && sccbWrite(reg, val);
}

/*
 * Write one Arducam table the way their wrSensorRegs8_8() does: every entry
 * in order, including the closing {0xFF, 0xFF}. That end entry is a bank
 * select (sensor bank), and the next table depends on it; see configure().
 * OV2640_YUV422 has a {0x00, 0x00} entry before its end, so the walk must
 * not stop there. The longest table used has under 200 entries; the cap only
 * stops a runaway walk.
 */
bool writeTable(const sensor_reg *t, const char *name)
{
    for (int i = 0; i < 512; i++) {
        if (!sccbWrite((uint8_t)t[i].reg, (uint8_t)t[i].val)) {
            Serial.printf("camera: %s: SCCB write 0x%02x = 0x%02x (entry %d) failed\n", name,
                          t[i].reg, t[i].val, i);
            return false;
        }
        if (t[i].reg == 0xFF && t[i].val == 0xFF) {
            return true;
        }
    }
    Serial.printf("camera: %s: no end entry\n", name);
    return false;
}

/* ---- bring-up ------------------------------------------------------------ */

bool chipFound()
{
    /* Reset the ArduChip first, as Arducam's Mini 2MP Plus examples do. */
    writeReg(kRegReset, 0x80);
    delay(100);
    writeReg(kRegReset, 0x00);
    delay(100);

    /* Two patterns, so a MISO stuck at one level cannot pass. */
    static const uint8_t patterns[] = { 0x55, 0xAA };
    uint8_t wrote = 0;
    uint8_t seen = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        bool ok = true;
        for (uint8_t p : patterns) {
            writeReg(kRegTest, p);
            wrote = p;
            seen = readReg(kRegTest);
            if (seen != p) {
                ok = false;
                break;
            }
        }
        if (ok) {
            return true;
        }
        delay(50);
    }
    Serial.printf("camera: no ArduChip on SPI: test register wrote 0x%02x, read 0x%02x. "
                  "Check CS (GPIO %d), SCLK/MISO/MOSI wiring and power.\n",
                  wrote, seen, SMARTBIN_PIN_CAM_CS);
    return false;
}

bool ov2640Found()
{
    uint8_t pid = 0;
    uint8_t ver = 0;
    if (!sccbWrite(kBankSel, kBankSensor) || !sccbRead(kPid, &pid) || !sccbRead(kVer, &ver)) {
        Serial.printf("camera: no answer from the OV2640 at I2C 0x%02x. Check SDA (GPIO %d), "
                      "SCL (GPIO %d) and pull-ups.\n",
                      kSccbAddr, SMARTBIN_PIN_I2C_SDA, SMARTBIN_PIN_I2C_SCL);
        return false;
    }
    if (pid != 0x26) {
        Serial.printf("camera: I2C 0x%02x answered with chip ID 0x%02x 0x%02x, not an OV2640\n",
                      kSccbAddr, pid, ver);
        return false;
    }
    if (ver != 0x41 && ver != 0x42) {
        Serial.printf("camera: OV2640 version byte 0x%02x is neither 0x41 nor 0x42; carrying on\n", ver);
    }
    Serial.printf("camera: OV2640 found (PID 0x%02x, VER 0x%02x)\n", pid, ver);
    return true;
}

/*
 * Arducam's sequence for the Mini 2MP Plus in JPEG mode, as their InitCAM()
 * and OV2640_set_JPEG_size() send it (PICO_SPI_CAM C/ArduCAM/ArduCAM.cpp),
 * then our QS write. Bank selects, traced through the tables:
 *   - soft reset in the sensor bank, 100 ms;
 *   - OV2640_JPEG_INIT switches banks itself and ends in the sensor bank;
 *   - OV2640_YUV422 sets, in the DSP bank, R_BYPASS = 0 (DSP on) and
 *     IMAGE_MODE = 0x10 (JPEG output), and ends in the sensor bank;
 *   - OV2640_JPEG starts with six DSP register numbers and no bank select,
 *     so with Arducam's writer they land in the sensor bank. We send them
 *     the same way: it is the sequence Arducam uses with this module;
 *   - COM10 = 0, then OV2640_320x240_JPEG, then the configured size table
 *     (for 320x240 the same table again, as in Arducam's examples);
 *   - QS in the DSP bank (ours: no Arducam table sets it), then 1 s for
 *     exposure to settle, as Arducam's streaming example waits.
 */
bool configure()
{
    if (!ovWrite(kBankSensor, kCom7, 0x80)) {
        return false;
    }
    delay(100);
    if (!writeTable(OV2640_JPEG_INIT, "OV2640_JPEG_INIT") ||
        !writeTable(OV2640_YUV422, "OV2640_YUV422") ||
        !writeTable(OV2640_JPEG, "OV2640_JPEG") ||
        !ovWrite(kBankSensor, kCom10, 0x00) ||
        !writeTable(OV2640_320x240_JPEG, "OV2640_320x240_JPEG") ||
        !writeTable(kSizeTable, "frame size table") ||
        !ovWrite(kBankDsp, kQs, SMARTBIN_JPEG_QUALITY)) {
        return false;
    }
    delay(1000);
    return true;
}

/* Index i in [from, to - 1) with b[i] == 0xFF and b[i + 1] == second. */
size_t findMarker(const uint8_t *b, size_t from, size_t to, uint8_t second)
{
    for (size_t i = from; i + 1 < to; i++) {
        if (b[i] == 0xFF && b[i + 1] == second) {
            return i;
        }
    }
    return kNone;
}

} // namespace

esp_err_t cameraInit()
{
    if (!chipFound() || !ov2640Found()) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!configure()) {
        return ESP_FAIL;
    }
    Serial.printf("camera: ready, %dx%d JPEG, QS %d, SPI %d Hz\n", SMARTBIN_FRAME_WIDTH,
                  SMARTBIN_FRAME_HEIGHT, SMARTBIN_JPEG_QUALITY, SMARTBIN_SPI_CLOCK_HZ);
    return ESP_OK;
}

esp_err_t cameraCapture(uint8_t *buf, size_t cap, size_t *len)
{
    *len = 0;

    /* Arducam's flush_fifo() and clear_fifo_flag() are both this one write. */
    writeReg(kRegFifoCtrl, kFifoClear);
    writeReg(kRegFifoCtrl, kFifoStart);
    const uint32_t start = millis();
    while ((readReg(kRegTrig) & kTrigCapDone) == 0) {
        if (millis() - start > SMARTBIN_CAPTURE_TIMEOUT_MS) {
            Serial.printf("camera: capture not done after %d ms\n", SMARTBIN_CAPTURE_TIMEOUT_MS);
            return ESP_ERR_TIMEOUT;
        }
        delay(1); /* let WiFi and the viewers run while the sensor fills the FIFO */
    }

    const uint32_t fifo = readReg(kRegFifoSize) | (uint32_t)readReg(kRegFifoSize + 1) << 8 |
                          (uint32_t)(readReg(kRegFifoSize + 2) & 0x7F) << 16;
    if (fifo == 0 || fifo >= kFifoMax) {
        Serial.printf("camera: implausible FIFO length %u\n", (unsigned)fifo);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /*
     * Burst read with CS held low throughout: raising it ends the burst. Whole
     * words only, because SPI.transfer() reads the bytes it sends in 32-bit
     * words; the up to 3 extra bytes come from past the end of the FIFO and
     * are dropped. MOSI sends 0x00 meanwhile. We stop at the JPEG end
     * (FF D9): the rest of the FIFO is padding.
     */
    const size_t want = std::min<size_t>((fifo + 3) & ~3u, cap);
    size_t got = 0;
    size_t soi = kNone;
    size_t eoi = kNone;
    select(true);
    SPI.transfer(kBurstRead);
    while (got < want) {
        const size_t n = std::min(want - got, kChunk);
        const size_t from = (got == 0) ? 0 : got - 1; /* an FF may end the last chunk */
        memset(buf + got, 0, n);
        SPI.transfer(buf + got, n);
        got += n;
        if (from == 0) {
            soi = findMarker(buf, 0, std::min(got, kSoiWindow + 1), 0xD8);
            if (soi == kNone) {
                break;
            }
        }
        eoi = findMarker(buf, std::max(from, soi + 2), got, 0xD9);
        if (eoi != kNone) {
            break;
        }
    }
    select(false);

    if (soi == kNone) {
        Serial.printf("camera: no JPEG start (FF D8) in the first %u bytes of a %u-byte FIFO\n",
                      (unsigned)kSoiWindow, (unsigned)fifo);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (eoi == kNone) {
        if (fifo > cap) {
            /* The first oversize frame and then one in 50: a scene that keeps
             * overflowing retries every 100 ms (frames.cpp) and would flood
             * the console. camera.dropped counts every one. */
            static uint32_t s_oversize;
            if (s_oversize++ % 50 == 0) {
                Serial.printf("camera: FRAME TOO BIG, dropped: FIFO holds %u bytes, buffer is %u "
                              "(%u so far; raise SMARTBIN_FRAME_BUF_SIZE)\n",
                              (unsigned)fifo, (unsigned)cap, (unsigned)s_oversize);
            }
            return ESP_ERR_INVALID_SIZE;
        }
        Serial.printf("camera: no JPEG end (FF D9) in a %u-byte FIFO\n", (unsigned)fifo);
        return ESP_ERR_INVALID_RESPONSE;
    }
    *len = eoi + 2 - soi;
    memmove(buf, buf + soi, *len);
    return ESP_OK;
}

#endif /* !SMARTBIN_TESTPATTERN */
