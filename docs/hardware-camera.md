# Camera hardware

How to wire, power and configure the ArduCAM Mini 2MP Plus, the one camera
module the firmware supports, and what it can do.

**Status (2026-11-04):** none of this has been checked on hardware. The
driver has not been built with the ESP toolchain. Pin and register facts
come from Arducam's and Espressif's code and docs, and are marked where they
are from memory or are estimates. The owner confirmed the module
([QUESTIONS.md](QUESTIONS.md) Q2), so the firmware builds with the Mini
selected by default. The test pattern stays available for a bare board.

The Arducam Mega 3MP / 5MP driver was removed on 2026-11-04; it is in git
history at a178ea9.

## The module

| | ArduCAM Mini 2MP Plus |
|---|---|
| Sensor | OmniVision OV2640, 2 MP |
| Host interface | SPI (ArduChip FIFO controller) **and** I2C (sensor, "SCCB") |
| Header signals | CS, MOSI, MISO, SCK, GND, VCC, SDA, SCL |
| Driver | `camera_driver_arducam_mini_2mp_plus` |

The header signal list is from memory of Arducam's product page and has not
been checked against a board. Go by the silkscreen on the module.

## Wiring (classic ESP32 DevKitC, `board/Kconfig` defaults)

The owner confirmed on 2026-11-04 that these defaults match the wiring and
that everything runs at 3.3 V. Whether SDA/SCL have external pull-ups is
still open (Q3).

| Module signal | ESP32 GPIO | Kconfig option |
|---|---|---|
| SCK | 18 | `SMARTBIN_PIN_SPI_SCLK` |
| MISO | 19 | `SMARTBIN_PIN_SPI_MISO` |
| MOSI | 23 | `SMARTBIN_PIN_SPI_MOSI` |
| CS | 5 | `SMARTBIN_PIN_CAM_CS` |
| SDA | 21 | `SMARTBIN_PIN_I2C_SDA` |
| SCL | 22 | `SMARTBIN_PIN_I2C_SCL` |
| VCC | 3V3 | - (see below) |
| GND | GND | - |

- **Shared I2C:** the ATECC608A is on the same SDA/SCL pair. The addresses do
  not clash: OV2640 at 7-bit `0x30`, ATECC608A at `0x60` by default. Use
  external 4.7 kΩ pull-ups to 3.3 V on SDA and SCL. The ESP32's internal
  pull-ups (`SMARTBIN_I2C_INTERNAL_PULLUPS`) are weak. It is not known here
  whether the Mini has pull-ups on board.
- **SPI mode 0**, clock `SMARTBIN_CAM_SPI_CLOCK_HZ`, 8 MHz by default.
  The Mini's maximum SPI clock is not confirmed here, so stay at 8 MHz until
  frames work.
- Keep the wires short and give everything a common ground. At 8 MHz,
  jumper wires of up to about 15 cm should be fine; that length is an
  estimate.
- 18/19/23/5 are the IOMUX pins of the classic ESP32's SPI3 (VSPI). With the
  default `SMARTBIN_SPI_HOST = 2` they are routed through the GPIO matrix.
  That is fine at these clocks; setting the host to 3 uses the IOMUX path
  directly.
- GPIO 5 is a strapping pin on the classic ESP32. On the camera it drives an
  input (CS), so it should not upset booting. This has not been checked.
- Only the camera is on this SPI bus. If you add another SPI device, first
  check that the camera releases MISO while its CS is high. Some Arducam
  boards are reported not to; this is unverified for the Mini.

## Power and voltage

- **Keep every signal at 3.3 V.** ESP32 GPIOs are not 5 V tolerant.
- Arducam lists the module as working from a 3.3 V or a 5 V supply. That
  is from memory of the product page and has not been checked here. Unless
  you have confirmed that the module's I/O stays at 3.3 V when VCC is 5 V,
  power it from the DevKitC's 3V3 pin.
- Current: the camera's draw is not measured. As a rough estimate it is
  around 100–200 mA while capturing, and it adds to the ESP32's WiFi peaks of
  a few hundred mA. A DevKitC's 3.3 V regulator and a USB port should cope,
  but brown-out resets during WiFi plus capture are the first symptom to
  watch for.

## Selecting the model and frame size

Run `idf.py menuconfig`. The Smart bin menus are under *Component config*,
unless the project moves them.

- **Smart bin: camera**
  - *Camera model*: `Arducam Mini 2MP Plus (OV2640, SPI + I2C)` (default)
    or `Test pattern (no camera attached)`.
  - *Frame size*: 320x240 (default), 640x480, 800x600 or 1600x1200.
  - *JPEG quality*: High, Default or Low.
  - *JPEG frame buffer size*: by default 32 KiB at 320x240, 48 KiB at
    640x480 and 64 KiB at the larger sizes. Two buffers are allocated, in
    internal RAM on the owner's board (no PSRAM). Frames bigger than this
    are dropped. See "RAM budget (estimated)" in `firmware/README.md`.
- **Smart bin: board wiring**: the pins, SPI host, SPI clock and I2C
  settings in the table above.
- **Smart bin: Arducam drivers**: *Capture timeout*, 2000 ms by default
  (an estimate with headroom).

The same choice as `sdkconfig.defaults` lines (example; the Mini is
already the default):

```
CONFIG_SMARTBIN_CAMERA_ARDUCAM_MINI_2MP_PLUS=y
CONFIG_SMARTBIN_CAMERA_FS_VGA=y
```

## Frame sizes and quality

The Mini 2MP Plus does all four sizes: 320x240, 640x480, 800x600 and
1600x1200, each with Arducam's own size table. Without PSRAM only the first
two are practical; see *Known limits*.

JPEG quality mapping:

| `camera_quality_t` | OV2640 QS register (0–63, lower is better) |
|---|---|
| High | 8 |
| Default | 12 |
| Low | 25 |

The QS values are starting points, and the QS write is the firmware's own:
Arducam's tables do not set QS. 12 is esp32-camera's example default; the
other two values are not measured.

## Known limits

- Each frame is a single-shot capture. The driver starts a capture, waits for
  the module's done flag, then reads the FIFO over SPI in 4 KiB chunks with
  CS held low for the whole frame. At 8 MHz the SPI transfer alone is about
  1 ms per KB (a 10 KB QVGA frame is about 10 ms), plus the wait for the
  sensor's next full frame. Frame rates are not measured.
- Frame sizes, estimated and scene-dependent, not measured: QVGA 5–15 KB, VGA
  15–40 KB, SVGA 25–60 KB, UXGA 80–250 KB. With the 64 KiB default at that
  size, UXGA will mostly fail with `ESP_ERR_INVALID_SIZE`. Two buffers big
  enough for UXGA need PSRAM, which the owner's board does not have; on it,
  320x240 (the default) and 640x480 are the practical sizes.
- `capture()` can return `ESP_ERR_TIMEOUT` (no done flag),
  `ESP_ERR_INVALID_SIZE` (frame bigger than the buffer) or
  `ESP_ERR_INVALID_RESPONSE` (no `FF D8` near the start, or no `FF D9`).
  Each of these drops one frame; the next capture starts fresh.
- The camera.h contract says drivers have no locking, so the capture task
  must be the only caller.

Specific to the Mini 2MP Plus:

- **The OV2640 register setup is Arducam's own for this module**, from
  their PICO_SPI_CAM repository (0BSD-style licence; the owner approved its
  use, Q12, 2026-11-04). The tables are vendored unmodified, and the driver
  sends them in the order Arducam's `InitCAM()` and
  `OV2640_set_JPEG_size()` do, then sets QS and waits 1 s, as Arducam's
  example does. Details and licence: `firmware/components/arducam/THIRD_PARTY.md`.
  This replaced the esp32-camera tables, which were never proven behind
  the ArduChip. Untested on hardware.
- JPEG output for the FIFO: Arducam's `OV2640_YUV422` table sets
  IMAGE_MODE (DSP 0xDA) to 0x10, JPEG on with HREF as the sensor drives it.
  The earlier driver forced that value itself after esp32-camera's tables;
  with Arducam's tables that rewrite is no longer needed and is gone.
- One quirk is kept on purpose. Arducam's table writer also sends each
  table's end entry `{0xFF, 0xFF}`, which selects the sensor bank. The next
  table, `OV2640_JPEG`, starts with six DSP register numbers and no bank
  select, so those six writes land in the sensor bank, with Arducam's
  library and with ours alike. The firmware reproduces Arducam's sequence
  byte for byte instead of "fixing" it. A host simulation (scratch, not
  committed) checked that the firmware's writes equal that sequence for all
  four sizes; that says nothing about the hardware.
- If frames are corrupt or black, check in this order: wiring and the
  bring-up log below; `capture not done` messages (raise the capture
  timeout); then a lower SPI clock (for example 4 MHz). The previous,
  esp32-camera-based register setup is in git history (commit 4b090f2 and
  earlier) if a second opinion on the sensor setup is ever needed.
- Image orientation (mirror or flip) on this module is unknown.
- Fixed-focus lens. The OV2640 is noisy in low light, and a closed bin is
  dark, so plan for lighting.
- The 8 MB frame buffer comes from ArduCAM's library constants. A FIFO
  length of 0 or 0x7FFFFF is treated as a failed capture.
- The ATECC608A's wake pulse holds SDA low for a while. The OV2640 should
  ignore it; this has not been checked.

## ESP32-S3 and ESP32-C3 pin caveats

The defaults above suit a classic ESP32 only. On the other chips several of
them are invalid or clash. Change them in *Smart bin: board wiring*.

**ESP32-S3**

- GPIO 19/20 are USB D-/D+ (USB-Serial-JTAG and OTG), so the default MISO 19
  takes the USB port away.
- GPIO 22–25 do not exist, so the default SCL 22 and MOSI 23 are invalid.
- GPIO 26–32 are used by flash/PSRAM on most modules, and 33–37 as well on
  octal-PSRAM modules (e.g. N8R8, N16R8).
- The strapping pins are 0, 3, 45 and 46.
- Suggestion (not tested): the SPI2 IOMUX pins SCLK 12, MOSI 11, MISO 13,
  CS 10, and I2C on SDA 8, SCL 9.

**ESP32-C3**

- Only GPIO 0–21 exist, so the default SCL 22 and MOSI 23 are invalid.
- GPIO 18/19 are USB D-/D+, so the default SCLK 18 and MISO 19 clash with
  USB.
- GPIO 12–17 are used by flash on most modules.
- The strapping pins are 2, 8 and 9. Avoid them for lines a module might
  drive during reset.
- The C3 has only SPI2: set `SMARTBIN_SPI_HOST = 2`.
- Suggestion (not tested): SCLK 4, MISO 5, MOSI 6, CS 7, SDA 1, SCL 3,
  through the GPIO matrix, which is fine at 8 MHz. GPIO 1 is a 32 kHz
  crystal pin; it is free only if no crystal is fitted.

## Bring-up checklist (what the logs should say)

1. `arducam_mini: on SPI2, CS GPIO 5, ...`: the SPI device is attached.
2. `OV2640 found (PID 0x26, VER 0x41/0x42)`.
3. `ready: 320x240 JPEG, ...`.

| Log | Likely cause |
|---|---|
| `no ArduChip on SPI: test register wrote 0x55, read 0xff` (Mini) | CS, SCK, MOSI or MISO wiring, or no power |
| `no answer from the OV2640 at I2C 0x30` | SDA/SCL swapped or missing, no pull-ups |
| `spi_bus_add_device failed ... (was board_init() called?)` | firmware order: `board_init()` must run first |
| `frame dropped: FIFO holds N bytes, buffer is M` | raise the frame buffer size, or lower the frame size or quality |
| `no JPEG start (FF D8)` / `no JPEG end (FF D9)` | sensor setup or timing; see the Mini list above |
| `capture not done after 2000 ms` | sensor not streaming, or the timeout is too short for the size |

## What only the hardware owner can tell us

- Whether SDA/SCL have external pull-ups (Q3).
- Whether frames decode and look right, and which way up they are.
- Whether the Mini's frames need any of the fixes listed above.
