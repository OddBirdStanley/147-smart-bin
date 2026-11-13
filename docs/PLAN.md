# 147-smart-bin: MVP plan

**MVP goal:** watch the bin's camera live on a phone over WiFi.

**Not in the MVP:** what the bin does with a scan result, TLS (it is explored but
not wired in), OTA, and a provisioning UI. On-board classification (one frame,
on request) was added after the MVP on 2026-11-11 (D11).

## Architecture

```
            bin                                   phone
 ┌────────────────────────────────┐
 │ ESP32 (Arduino-ESP32 2.0.17)   │  WiFi   any browser
 │  ├ SPI ── Arducam (camera)     │ ──────▶ http://smartbin.local/  (or the IP)
 │  ├ Wire ─ Arducam SCCB (Mini)  │
 │  ├ Wire ─ ATECC608A (probe)    │
 │  └ HTTP :80  /  /stream        │
 │              /capture          │
 │              /api/status       │
 │              /api/classify     │
 └────────────────────────────────┘
```

Firmware (`firmware/`, PlatformIO): `setup()` starts the buses, the optional SE
probe, the capture task and its two frame buffers, WiFi, mDNS and HTTP.
`loop()` answers `/`, `/capture` and `/api/status`; each `/stream` viewer gets
its own task, so a stream never blocks the other endpoints.

WiFi joins your network (STA) when credentials are configured. If it fails, or no
credentials are set, the bin opens its own access point (AP).

## Decisions (lead, 2026-11-04; all revisable)

| # | Decision | Why |
|---|---|---|
| D1 | ~~ESP-IDF (C), the newest v5.x stable, pinned in `scripts/`. Not Arduino.~~ **Superseded by D10 (2026-11-07).** | First-class ATECC608A support (esp-cryptoauthlib, esp-tls secure-element hooks). Kconfig handles the hardware we don't know yet. |
| D2 | MJPEG over HTTP | Phone browsers play it in an `<img>` with no app. Not yet tested on a real phone. |
| D3 | The ESP32 serves the viewer page itself, as one file with no external resources | It works on the bin's own AP with no internet. |
| D4 | Unknown hardware details are build options with defaults, not blockers (Kconfig until D10; now `#define`s in `firmware/include/config.h`) | See `QUESTIONS.md`. |
| D5 | A test-pattern camera, plus a PC mock of the API | The whole path runs with no camera, and the viewer runs with no ESP32. |
| D6 | ATECC608A use is read-only: no zone writes, no lock, no key generation anywhere in code. Since 2026-11-07 the firmware sends only Info(Revision) and config-zone Reads: no GenKey in any mode, no Random, no Nonce, no OTP read. | Locking is irreversible. That is the owner's call. |
| D7 | ~~`board` owns one I2C bus (new `i2c_master` driver) and one SPI bus~~ **Superseded by D10 (2026-11-07): it now means Arduino's `Wire` and `SPI` objects, set up once in `setup()` and shared.** | Camera SCCB and the ATECC608A share I2C. (The legacy/new driver abort cannot happen on ESP-IDF 4.4, which has only the legacy driver.) |
| D8 | Frame broker: one capture task fills two buffers, and stream clients read the latest frame | The camera FIFO is single-reader. Drivers are never called concurrently. |
| D9 | Hardware as answered on 2026-11-04: classic ESP32 with no PSRAM, Arducam Mini 2MP Plus, the DevKitC default pins, 3.3 V. The ATECC608A is not installed, so the secure element is off by default and its code is left out of the build. The Mega driver is removed (it is in git history at a178ea9). | The owner's answers to Q1–Q4. |
| D10 | PlatformIO + Arduino-ESP32 2.0.17 (`platform = espressif32@6.9.0`, ESP-IDF 4.4.7 underneath), board `esp32dev`, no registry libraries. Replaces D1 (2026-11-07). The ESP-IDF tree is at tag `esp-idf-final`. **Amended 2026-11-11 (owner): prefer an existing library over building it in-house; a registry library is allowed when pinned to an exact version in `lib_deps` (the first build of an env then downloads it once). The whole build is now `-std=gnu++17` (ESP_TF needs it).** | The owner asked for a simpler firmware. With one known board and camera, the IDF's flexibility (Kconfig, component vtables, managed components) cost more than it gave. Cost: the core's prebuilt IDF 4.4 has no secure-element TLS (`docs/security.md` §3, §8), so the TLS phase needs its own route. |
| D11 | On-board classification on request (2026-11-11, the owner's request): `POST /api/classify` classifies the first frame captured after the request with the collaborator's MobileNetV1 0.25 int8 model (`tinyML/`, the 25-epoch export, copied to `firmware/model/` with its sha256). TFLM + ESP-NN come from ESP_TF 2.1.1; the JPEG is decoded by the core's `esp_jpg_decode()` straight into a TF-exact bilinear resize, with no full-frame RGB buffer. Memory (115,848 bytes, host-measured) is taken once after WiFi and only if 48 KiB stays free; otherwise the classifier reports not ready and the rest runs as before. `SMARTBIN_CLASSIFIER_ENABLE` (default 1); env `camera-noml` builds without it. | The owner asked for it, with a viewer button. One shot on request keeps the camera stream and RAM budget intact; no PSRAM rules out a full-frame decode. |
| D12 | MQTT over TLS (the collaborator's EMQX Cloud telemetry, PubSubClient) uses ArduinoBearSSL 1.8.0's `BearSSLClient` over a plain `WiFiClient`, all static, instead of the core's `WiFiClientSecure` (2026-11-13). Its buffers (8,005 B in, 597 B out) and state are one 15,176-byte object in `.bss`. Broker verification stays off by default as before (`SMARTBIN_MQTT_TLS_VERIFY=0`, a small accept-any X.509 engine, SNI kept); 1 verifies against the library's roots plus `include/mqtt_ca.h`, after SNTP. The HTTP server is back behind `SMARTBIN_HTTP_ENABLE` (default 0, as 32ff4e5 left it). | The core's prebuilt mbedTLS keeps two ~16.5 KB heap buffers per connection, allocated in `loop()` after the classifier's 115,848 bytes, and the board ran out of memory. BearSSL allocates nothing and its memory is counted before the classifier's heap check. Cost: TLS 1.2 at most, and records over ~8 KB fail unless the input buffer is raised (+8.7 KB) or the broker honours the 512-byte max_fragment_length BearSSL asks for. Heap gain on the board not measured yet. |

## Frozen contracts

Lanes code against these. Change them only through the lead.

- `firmware/src/camera.h`: `cameraInit()` and `cameraCapture()`, one camera
  per build (no vtable); `arducam.cpp`, or `testpattern.cpp` in that env
- `firmware/include/config.h`: every build option and pin name, each
  `#ifndef`-guarded so `build_flags` can override it
- `firmware/src/se.h`: read-only SE probe. `config.h` defines
  `SMARTBIN_SE_ENABLE` (0/1) and `SMARTBIN_SE_I2C_ADDR` (7-bit, 0 = auto-probe).
- `docs/API.md`: HTTP endpoints, shared by the firmware, the mock, and the viewer
- `firmware/testpattern/frame_01..10.jpg`: 320x240 test frames (ffmpeg
  `testsrc`), used by the `testpattern` env and by the mock

## Lanes

| Lane | Branch | Owns |
|---|---|---|
| L1 fw-core | `lane/fw-core` | `firmware/platformio.ini`, `firmware/src/` (`main`, `frames`, `http`, `status_json`, `testpattern`), `firmware/test_host/` (except the SE test), `firmware/README.md` |
| L2 arducam | `lane/arducam` | `firmware/src/arducam.cpp`, `firmware/third_party/`, `docs/hardware-camera.md` |
| L3 secure element | `lane/se` | `firmware/src/se.cpp`, `firmware/src/se_proto.*`, `firmware/test_host/test_se_proto.c`, `docs/security.md` |
| L4 viewer + mock | `lane/viewer` | `firmware/www/`, `tools/` |

Lane paths were updated for the PlatformIO tree on 2026-11-07; the lanes
themselves finished on 2026-11-04.

The lead owns `docs/PLAN.md`, `docs/QUESTIONS.md`, `docs/API.md`, `README.md`, and
the frozen contracts. Lanes merge into `main` in the order L1, L2, L3, L4, and
the build check runs after that merge.

## Status

- 2026-11-04: scaffold committed. Lanes L1–L4 started.
- 2026-11-04: L1, L2 and L4 merged into `main`. ESP-IDF is pinned to v5.5.6. Results
  on the merged tree: L1's host tests, 56 checks, pass; L4's mock tests, 9, pass.
  L1 and L2 syntax-checked their C with host gcc against IDF headers. That is not a
  real build: nothing has been compiled with the ESP toolchain, and nothing has run
  on hardware or a phone. L3 (secure element) is still running.
- 2026-11-04: L3 merged. The owner answered Q1–Q4 and Q12, and the secure element
  was switched off and left out of the build. The fit lane is merged:
  - The Mega driver is removed. The Mini 2MP Plus is the default camera, using
    Arducam's own OV2640 tables (PICO_SPI_CAM).
  - The board settings are now 4 MB flash with two OTA slots and no PSRAM.
  - Frame buffers are sized for internal RAM. The RAM budget is an estimate, and
    the boot log prints the real figures.
  - Six mismatches between the mock and the API, and three in the viewer, are fixed.
  - Results on main: 56 host checks, 689 SE checks and 15 mock tests pass, plus
    host-gcc syntax checks. There is still no real build.
- ~~The toolchain will be `cam/idfbox.sh`, a bwrap box the owner runs. It is being
  written.~~ Superseded by D10.
- 2026-11-04: the owner added the GitHub remote (OddBirdStanley/147-smart-bin)
  and pushed `master` (Q11).
- 2026-11-07: the firmware is rewritten for PlatformIO + Arduino-ESP32 2.0.17
  (D10) on branch `arduino`; the ESP-IDF tree is tagged `esp-idf-final`.
  - The HTTP contract (`docs/API.md`) is unchanged. `/stream` is served on
    port 80 by a task per viewer, with no second port and no redirect.
  - One camera driver instead of the vtable; the test pattern is its own env.
    The SE probe is its own env, off by default, and now sends only Info and
    config-zone Reads (D6).
  - First real builds: all three envs (`camera`, `testpattern`, `camera-se`)
    build with no warnings from our files. Static RAM 47,432–47,472 bytes;
    app 805,705–866,145 bytes in a 1,966,080-byte OTA slot (`min_spiffs.csv`).
  - Results: 595 SE checks and 27 status-JSON checks (plus 7 JSON documents
    parsed by Python) pass under ASan/UBSan; 15 mock tests pass.
  - Size: our firmware C went from 4,346 lines (plus 571 of CMake, Kconfig,
    sdkconfig and scripts) to 2,127 lines in `src/` (plus 170 in `include/`
    and 53 in `platformio.ini`); tests from 1,454 to 599 lines. Nothing has
    run on hardware yet.
- 2026-11-09: the viewer has a Label menu (Bottle, Can, Other), and snapshots are
  saved as `LABEL-YYYYMMDDTHHMMSS.jpg` in the phone's local time (see
  `tools/README.md`). Mock and page tests: 18 pass, 2 of them new. The `camera`
  env still builds (app 806,729 bytes). Not tried in a browser or on a phone.
- 2026-11-11: the collaborator's TinyML model (`tinyML/`, MobileNetV1 0.25, 96x96
  int8, recyclable/trash) is wired into the firmware (D11), and the viewer has a
  Classify button next to Snapshot. Lanes `classify-fw` and `classify-ui`, merged.
  - Builds: `camera` static RAM 51,084 bytes, app 1,208,785 bytes (61 % of the
    slot), 0 warnings from our files. `testpattern`, `camera-se` and the new
    `camera-noml` build too (lane figures).
  - Host results: 595 SE checks, 298 status-JSON checks (plus 12 JSON documents),
    12 bilinear cases byte-exact against TF's formula, 32 mock and page tests.
    A host build of the same TFLM code, fed the 9 validation photos through the
    firmware's resize (PIL decoding, not TJpgDec), classified all 9 correctly;
    one trash photo scored 0.531, close to the 0.5 threshold.
  - Not measured: heap after WiFi (the classifier needs 115,848 bytes plus a
    48 KiB reserve), decode and invoke time, TJpgDec vs libjpeg pixel drift. ESP_TF's
    author has tested only the ESP32-S3 on core 3.x. Nothing has run on the board,
    in a browser or on a phone.
- 2026-11-13: branch `mqtt-bearssl`: MQTT's TLS moves from the core's mbedTLS
  to ArduinoBearSSL (D12), to cut RAM. HTTP is back behind
  `SMARTBIN_HTTP_ENABLE` (off by default), and `camera-noml` builds again (it
  had lost PubSubClient).
  - Builds: `camera` static RAM 68,948 bytes (master 52,236; +16,712, the TLS
    state moved off the heap), app 1,342,425 bytes (master 1,358,421).
    Measured at the TLS commit; final figures for all four envs are in
    `firmware/README.md` *Envs*.
  - Checked on the host: BearSSL's ClientHello asks for 512-byte records
    (max_fragment_length) with these buffers, and keeps SNI.
  - Not measured: the heap and stack on the board, the handshake time, and
    whether the classifier still clears its 32 KiB reserve now that the TLS
    memory is taken before its check (by arithmetic it may not). Nothing of
    this has run on hardware.
  - Then, to make the classifier fit with HTTP off: its heap reserve is a
    knob, `SMARTBIN_CLASSIFIER_HEAP_RESERVE`, 20 KiB with HTTP off (an
    estimate for the MQTT connection and WiFi) and unchanged with HTTP on;
    frame buffers are 12 KiB with HTTP off; and the hotspot join is STA
    only, since AP+STA also started the driver's own soft AP (an open
    `ESP_XXXXXX` network by default). By arithmetic from the 2026-11-11
    boot, about 26 KB stays free after the classifier against the 20 KiB
    reserve; with HTTP on it still does not fit. `firmware/README.md`
    *First hardware run* has the budget and the next levers. Not run on
    the board.
