# Camera hardware

How to wire, power and configure the two Arducam modules the firmware
supports, and what each one can do.

**Status (2026-11-04):** none of this has been checked on hardware. The
drivers have not been built with the ESP toolchain. Pin and register facts
come from Arducam's and Espressif's code and docs, and are marked where they
are from memory or are estimates. Until the owner confirms the module (see
[QUESTIONS.md](QUESTIONS.md) Q2), the firmware builds with the test pattern
selected.

## Which module is it?

| | ArduCAM Mini 2MP Plus | Arducam Mega 3MP / 5MP |
|---|---|---|
| Sensor | OmniVision OV2640, 2 MP | 3 MP or 5 MP; the boot log names it |
| Host interface | SPI (FIFO controller) **and** I2C (sensor, "SCCB") | SPI only |
| Header signals | CS, MOSI, MISO, SCK, GND, VCC, SDA, SCL | CS, MOSI, MISO, SCK, GND, VCC |
| Driver | `camera_driver_arducam_mini_2mp_plus` | `camera_driver_arducam_mega` |

The header signal lists are from memory of Arducam's product pages and have
not been checked against a board. Go by the silkscreen on the module.

## Wiring (classic ESP32 DevKitC, `board/Kconfig` defaults)

| Module signal | ESP32 GPIO | Kconfig option | Mini 2MP Plus | Mega |
|---|---|---|---|---|
| SCK | 18 | `SMARTBIN_PIN_SPI_SCLK` | yes | yes |
| MISO | 19 | `SMARTBIN_PIN_SPI_MISO` | yes | yes |
| MOSI | 23 | `SMARTBIN_PIN_SPI_MOSI` | yes | yes |
| CS | 5 | `SMARTBIN_PIN_CAM_CS` | yes | yes |
| SDA | 21 | `SMARTBIN_PIN_I2C_SDA` | yes | not connected |
| SCL | 22 | `SMARTBIN_PIN_I2C_SCL` | yes | not connected |
| VCC | 3V3 | - | see below | see below |
| GND | GND | - | yes | yes |

- **Shared I2C:** the ATECC608A is on the same SDA/SCL pair. The addresses do
  not clash: OV2640 at 7-bit `0x30`, ATECC608A at `0x60` by default. Use
  external 4.7 kΩ pull-ups to 3.3 V on SDA and SCL. The ESP32's internal
  pull-ups (`SMARTBIN_I2C_INTERNAL_PULLUPS`) are weak. It is not known here
  whether the Mini has pull-ups on board.
- **SPI mode 0**, clock `SMARTBIN_CAM_SPI_CLOCK_HZ`, 8 MHz by default.
  Arducam's own ESP-IDF examples for the Mega use 12 MHz on ESP32/ESP32-S2
  and 8 MHz on ESP32-C3. The Mini's maximum is not confirmed here, so stay at
  8 MHz until frames work.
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
  boards are reported not to; this is unverified for these two.

## Power and voltage

- **Keep every signal at 3.3 V.** ESP32 GPIOs are not 5 V tolerant.
- Arducam lists both modules as working from a 3.3 V or a 5 V supply. That
  is from memory of the product pages and has not been checked here. Unless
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
  - *Camera model*: `Arducam Mini 2MP Plus (OV2640, SPI + I2C)` or
    `Arducam Mega 3MP / 5MP (SPI only)`.
  - *Frame size*: 320x240 (default), 640x480, 800x600 or 1600x1200.
  - *JPEG quality*: High, Default or Low.
  - *JPEG frame buffer size*: 64 KiB by default. Two buffers are allocated.
    Frames bigger than this are dropped.
- **Smart bin: board wiring**: the pins, SPI host, SPI clock and I2C
  settings in the table above.
- **Smart bin: Arducam drivers**: *Capture timeout*, 2000 ms by default
  (an estimate with headroom).

The same choice as `sdkconfig.defaults` lines (example):

```
CONFIG_SMARTBIN_CAMERA_ARDUCAM_MINI_2MP_PLUS=y
CONFIG_SMARTBIN_CAMERA_FS_VGA=y
```

## What each model supports

| Frame size | Mini 2MP Plus | Mega, sensor id 0x85–0x87 | Mega, sensor id 0x81–0x84 ("legacy") |
|---|---|---|---|
| 320x240 | yes | yes | yes |
| 640x480 | yes | yes | yes |
| 800x600 | yes | yes | **no**: init returns `ESP_ERR_NOT_SUPPORTED` |
| 1600x1200 | yes | yes | yes |

The Mega's sensor id is in the boot log and in the driver name, for example
`Arducam Mega 5MP (sensor id 0x85)`. The legacy split and the missing
800x600 mode come from Arducam's Mega SDK (`legacyMode()` and the
`CameraInfo_*_legacy` tables).

JPEG quality mapping:

| `camera_quality_t` | Mini: OV2640 QS register (0–63, lower is better) | Mega: quality register 0x2A |
|---|---|---|
| High | 8 | 0 (high) |
| Default | 12 | 1 (default) |
| Low | 25 | 2 (low) |

The Mini's QS values are starting points. esp32-camera's examples default to
12; the other two values are not measured.

## Known limits

Both modules:

- Each frame is a single-shot capture. The driver starts a capture, waits for
  the module's done flag, then reads the FIFO over SPI in 4 KiB chunks with
  CS held low for the whole frame. At 8 MHz the SPI transfer alone is about
  1 ms per KB (a 10 KB QVGA frame is about 10 ms), plus the wait for the
  sensor's next full frame. Frame rates are not measured.
- Frame sizes, estimated and scene-dependent, not measured: QVGA 5–15 KB, VGA
  15–40 KB, SVGA 25–60 KB, UXGA 80–250 KB. With the default 64 KiB buffer,
  UXGA will mostly fail with `ESP_ERR_INVALID_SIZE`. Raise
  `SMARTBIN_CAMERA_FRAME_BUF_SIZE` for UXGA; two big buffers need PSRAM.
- `capture()` can return `ESP_ERR_TIMEOUT` (no done flag),
  `ESP_ERR_INVALID_SIZE` (frame bigger than the buffer) or
  `ESP_ERR_INVALID_RESPONSE` (no `FF D8` near the start, or no `FF D9`).
  Each of these drops one frame; the next capture starts fresh.
- The camera.h contract says drivers have no locking, so the capture task
  must be the only caller.

ArduCAM Mini 2MP Plus:

- **The OV2640 register setup is esp32-camera's (Apache-2.0), not ArduCAM's.**
  ArduCAM's tuned tables are under a copyleft licence (LGPL), so they are not
  used; see `firmware/components/arducam/THIRD_PARTY.md`. esp32-camera's
  tables are proven with the OV2640 wired straight to an ESP32, but not
  behind the Mini's ArduChip FIFO controller. If frames are corrupt or black,
  try in this order:
  1. In `ov2640_set_jpeg()`, remove the three writes that clear
     `IMAGE_MODE_HREF_VSYNC`. They are our one deviation from esp32-camera
     (HREF timing as ArduCAM sets it).
  2. Change the PCLK divider (`pclk_div` in `ov2640_set_framesize()`;
     esp32-camera uses 8, or 12 at UXGA).
  3. Ask the owner whether ArduCAM's tables from PICO_SPI_CAM may be used
     (the licence there is unclear).
- Image orientation (mirror or flip) on this module is unknown.
- Fixed-focus lens. The OV2640 is noisy in low light, and a closed bin is
  dark, so plan for lighting.
- The 8 MB frame buffer comes from ArduCAM's library constants. A FIFO
  length of 0 or 0x7FFFFF is treated as a failed capture.
- The ATECC608A's wake pulse holds SDA low for a while. The OV2640 should
  ignore it; this has not been checked.

Arducam Mega:

- Everything goes through SPI. Nothing of the Mega appears on the I2C bus.
- If no Mega is attached, detection retries for up to about 1.7 s before
  `init()` returns `ESP_ERR_NOT_FOUND`.
- 5 MP autofocus is not used (the SDK's `setAutoFocus()` is never called).
  Focus is whatever the module does at power-on; that behaviour is unknown
  here.
- Sensor id 0x87 (a 2 MP Mega) is accepted too, although only the 3 MP and
  5 MP were planned for.
- How long the Mega takes per capture is unknown. Raise the capture timeout
  if `ESP_ERR_TIMEOUT` appears at large sizes.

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

1. `arducam_mini: on SPI2, CS GPIO 5, ...` (or `arducam_mega: ...`): the
   SPI device is attached.
2. Mini: `OV2640 found (PID 0x26, VER 0x41/0x42)`. Mega:
   `Arducam Mega 5MP (sensor id 0x85), firmware 20yy-mm-dd, ...`.
3. `ready: 320x240 JPEG, ...`.

| Log | Likely cause |
|---|---|
| `no ArduChip on SPI: test register wrote 0x55, read 0xff` (Mini) | CS, SCK, MOSI or MISO wiring, or no power |
| `no Arducam Mega on SPI (idle flag never set)` | the same, for the Mega |
| `no answer from the OV2640 at I2C 0x30` | SDA/SCL swapped or missing, no pull-ups |
| `spi_bus_add_device failed ... (was board_init() called?)` | firmware order: `board_init()` must run first |
| `frame dropped: FIFO holds N bytes, buffer is M` | raise the frame buffer size, or lower the frame size or quality |
| `no JPEG start (FF D8)` / `no JPEG end (FF D9)` | sensor setup or timing; see the Mini list above |
| `capture not done after 2000 ms` | sensor not streaming, or the timeout is too short for the size |

## What only the hardware owner can tell us

- The exact module (Q2) and, for a Mega, the sensor id printed at boot.
- The chip and board (Q1), and the actual wiring and supply (Q3).
- Whether frames decode and look right, and which way up they are.
- Whether the Mini's frames need any of the fixes listed above.
