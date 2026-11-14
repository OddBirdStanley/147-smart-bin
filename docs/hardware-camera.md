# Camera hardware

How to wire, power and configure the ArduCAM Mini 2MP Plus, the one camera
module the firmware supports, and what it can do.

**Status (2026-11-14):** the driver (`firmware/src/arducam.cpp`, Arduino
`SPI` and `Wire`) has run once: on 2026-11-11 the owner's board booted a
`camera` build and found the OV2640. Whether frames came and looked right is
not recorded, so the rest of this file is still unchecked on hardware. Pin
and register facts come from Arducam's and Espressif's code and docs, and
are marked where they are from memory or are estimates. The owner
confirmed the module ([QUESTIONS.md](QUESTIONS.md) Q2), so the default
`camera` env drives the Mini. The `testpattern` env stays available for a
bare board.

The Arducam Mega 3MP / 5MP driver was removed on 2026-11-04; it is in git
history at a178ea9.

## The module

| | ArduCAM Mini 2MP Plus |
|---|---|
| Sensor | OmniVision OV2640, 2 MP |
| Host interface | SPI (ArduChip FIFO controller) **and** I2C (sensor, "SCCB") |
| Header signals | CS, MOSI, MISO, SCK, GND, VCC, SDA, SCL |
| Driver | `firmware/src/arducam.cpp` |

The header signal list is from memory of Arducam's product page and has not
been checked against a board. Go by the silkscreen on the module.

## Wiring (classic ESP32 DevKitC, `config.h` defaults)

The owner confirmed on 2026-11-04 that these defaults match the wiring and
that everything runs at 3.3 V. Whether SDA/SCL have external pull-ups is
still open (Q3).

| Module signal | ESP32 GPIO | `config.h` option |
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
  external 4.7 kΩ pull-ups to 3.3 V on SDA and SCL. Arduino's `Wire`
  always turns the ESP32's internal pull-ups on, and they are weak. It is
  not known here whether the Mini has pull-ups on board.
- **SPI mode 0**, clock `SMARTBIN_SPI_CLOCK_HZ`, 8 MHz by default.
  The Mini's maximum SPI clock is not confirmed here, so stay at 8 MHz until
  frames work.
- Keep the wires short and give everything a common ground. At 8 MHz,
  jumper wires of up to about 15 cm should be fine; that length is an
  estimate.
- Arduino's `SPI` object is the classic ESP32's SPI3 (VSPI). 18/19/23/5
  are its IOMUX pins, but the Arduino core routes SPI pins through the GPIO
  matrix whatever they are. That should be fine at 8 MHz; it is not
  verified. CS is a plain GPIO that the driver drives itself.
- GPIO 5 is a strapping pin on the classic ESP32. On the camera it drives an
  input (CS), so it should not upset booting. This has not been checked.
- Only the camera is on this SPI bus. If you add another SPI device, first
  check that the camera releases MISO while its CS is high. Some Arducam
  boards are reported not to; this is unverified for the Mini. The course
  kit's `include/iot_pins.h` puts its OLED's CS on GPIO 5, the camera's CS:
  that map is the kit's, not the firmware's (`firmware/README.md`, *Lab-kit
  headers*).

## Power and voltage

- **Keep every signal at 3.3 V.** ESP32 GPIOs are not 5 V tolerant. The
  same goes for the ultrasonic sensor's echo on GPIO 27, whose level is not
  known yet ([QUESTIONS.md](QUESTIONS.md) Q13).
- Arducam lists the module as working from a 3.3 V or a 5 V supply. That
  is from memory of the product page and has not been checked here. Unless
  you have confirmed that the module's I/O stays at 3.3 V when VCC is 5 V,
  power it from the DevKitC's 3V3 pin.
- Current: the camera's draw is not measured. As a rough estimate it is
  around 100–200 mA while capturing, and it adds to the ESP32's WiFi peaks of
  a few hundred mA. A DevKitC's 3.3 V regulator and a USB port should cope,
  but brown-out resets during WiFi plus capture are the first symptom to
  watch for.

## Selecting the camera and frame size

The camera is picked by the PlatformIO env: `camera` (the Mini, default) or
`testpattern` (no camera attached). Everything else is a `#define` in
`firmware/include/config.h`, overridable from `build_flags`:

- `SMARTBIN_FRAME_WIDTH`: 320 (default), 640, 800 or 1600; the height is
  3/4 of it. Any other value fails the build.
- `SMARTBIN_JPEG_QUALITY`: the OV2640 QS register, 0–63, 12 by default.
- `SMARTBIN_FRAME_BUF_SIZE`: by default, at 320x240, 12 KiB with the HTTP
  server off (`SMARTBIN_HTTP_ENABLE=0`, the default) and 16 KiB with it on;
  48 KiB at 640x480 and 64 KiB at the larger sizes. Two buffers are
  allocated, in internal RAM on the owner's board (no PSRAM). Frames bigger
  than this are dropped and logged as `FRAME TOO BIG`. See *RAM* in
  `firmware/README.md`.
- `SMARTBIN_CAPTURE_TIMEOUT_MS`: 2000 by default (an estimate with
  headroom).
- The pins, the SPI clock and the I2C clock in the table above.

For example, 640x480 at a lower quality:

```ini
[env:camera]
build_flags = -DSMARTBIN_FRAME_WIDTH=640 -DSMARTBIN_JPEG_QUALITY=20
```

## Frame sizes and quality

The Mini 2MP Plus does all four sizes: 320x240, 640x480, 800x600 and
1600x1200, each with Arducam's own size table. Without PSRAM only the first
two are practical; see *Known limits*.

JPEG quality is the OV2640's QS register (0–63, lower is better and
bigger), written by the firmware after the size table: Arducam's tables do
not set QS. 12 is esp32-camera's example default. About 8 for high and 25
for low quality are starting points carried over from the ESP-IDF
version's presets, not measured.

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
- `cameraCapture()` can return `ESP_ERR_TIMEOUT` (no done flag),
  `ESP_ERR_INVALID_SIZE` (frame bigger than the buffer) or
  `ESP_ERR_INVALID_RESPONSE` (no `FF D8` near the start, or no `FF D9`).
  Each of these drops one frame; the next capture starts fresh.
- `camera.h` has no locking, so the capture task in `frames.cpp` is the
  only caller.

Specific to the Mini 2MP Plus:

- **The OV2640 register setup is Arducam's own for this module**, from
  their PICO_SPI_CAM repository (0BSD-style licence; the owner approved its
  use, Q12, 2026-11-04). The tables are vendored unmodified, and the driver
  sends them in the order Arducam's `InitCAM()` and
  `OV2640_set_JPEG_size()` do, then sets QS and waits 1 s, as Arducam's
  example does. Details and licence: `firmware/third_party/THIRD_PARTY.md`.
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

## Other ESP32 chips

The firmware targets the classic ESP32 only (`board = esp32dev`). The
ESP-IDF version's notes on ESP32-S3 and ESP32-C3 pins (USB on GPIO 18–20,
missing GPIO 22/23, the C3's single SPI host) are in git history at tag
`esp-idf-final`, for whoever ports it.

## Bring-up checklist (what the logs should say)

1. `camera: OV2640 found (PID 0x26, VER 0x41/0x42)`. The ArduChip test
   register check before it logs only on failure.
2. `camera: ready, 320x240 JPEG, QS 12, SPI 8000000 Hz`.
3. `camera: Arducam Mini 2MP Plus (OV2640) ready (capture task stack: ...)`.

| Log | Likely cause |
|---|---|
| `no ArduChip on SPI: test register wrote 0x55, read 0xff` (Mini) | CS, SCK, MOSI or MISO wiring, or no power |
| `no answer from the OV2640 at I2C 0x30` | SDA/SCL swapped or missing, no pull-ups |
| `I2C 0x30 answered with chip ID ..., not an OV2640` | another device at 0x30, or a different sensor |
| `FRAME TOO BIG, dropped: FIFO holds N bytes, buffer is M (K so far; ...)` | raise the frame buffer size, or lower the frame size or quality. Logged for the first oversize frame and then one in 50; `camera.dropped` counts them all |
| `no JPEG start (FF D8)` / `no JPEG end (FF D9)` | sensor setup or timing; see the Mini list above |
| `capture not done after 2000 ms` | sensor not streaming, or the timeout is too short for the size |

## What only the hardware owner can tell us

- Whether SDA/SCL have external pull-ups (Q3).
- Whether frames decode and look right, and which way up they are. With
  HTTP off (the default) there is no stream to look at; build with
  `-DSMARTBIN_HTTP_ENABLE=1` to see frames, at the cost of the classifier's
  memory (`firmware/README.md`, *Classifier* → *Memory*).
- Whether the Mini's frames need any of the fixes listed above.
