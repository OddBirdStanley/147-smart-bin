# smartbin firmware (PlatformIO + Arduino-ESP32)

Firmware for the smart bin's ESP32. It streams the camera as MJPEG over WiFi,
serves the viewer page itself, and classifies what is in front of the camera
as trash or recyclable on request. The HTTP API is in
[`../docs/API.md`](../docs/API.md). Telemetry goes to a cloud MQTT broker
over TLS (*Cloud (MQTT over TLS)*); since 2026-11-13 the HTTP server is off
by default (`SMARTBIN_HTTP_ENABLE`).

**Status (2026-11-13): builds; MQTT over BearSSL has not run on hardware.**
All four envs build with no warnings from our files, and the host tests
pass. The owner's board has booted earlier builds (*Classifier* →
*Memory*); this one has not run on an ESP32, a phone or a real network
yet; see *Not verified yet* at the end.
The ESP-IDF version this replaces is at tag `esp-idf-final`.

## Toolchain

PlatformIO Core with `platform = espressif32@6.9.0`, which brings the
Arduino-ESP32 core 2.0.17 on ESP-IDF 4.4.7 and the xtensa-esp32 8.4.0
toolchain. Board `esp32dev` (classic ESP32, 4 MB flash, no PSRAM). Besides
the core's own libraries (SPI, Wire, WiFi, ESPmDNS, Preferences) there are
three registry libraries, pinned in `platformio.ini` `lib_deps`:
**ESP_TF 2.1.1** (TensorFlow Lite Micro with ESP-NN) for the classifier,
**PubSubClient 2.8** (MQTT) and **ArduinoBearSSL 1.8.0** (TLS). ArduinoBearSSL's
own dependencies (Arduino_SecureElement 1.0.1, ArduinoECCX08 1.4.1,
Arduino_SE05X 0.0.2) are pinned too but never compiled (`lib_ignore`; on
this board ArduinoBearSSL uses none of their code). PlatformIO downloads
them on the first build of an env that uses them; after that, builds need
no network. The owner allowed registry libraries on 2026-11-11, an
exception to PLAN D10. ESP_TF needs C++17, so the whole build uses
`-std=gnu++17` instead of the core's gnu++11.

## Build, flash, monitor

From the repository root:

```sh
pio run -d firmware                    # build the default env (camera)
pio run -d firmware -e testpattern     # build another env
pio run -d firmware -t upload          # build and flash the default env
pio device monitor -b 115200           # serial log (Ctrl+C quits)
```

Add `-e <env>` to `upload` to flash another env. With
`SMARTBIN_HTTP_ENABLE=1`, near its end the boot log prints the address to
open, for example `ready: http://smartbin.local/ or http://192.168.1.50/`.
On Windows, see *Windows* below.

## Envs

| Env | What | RAM (static) | Flash (app) |
|---|---|---|---|
| `camera` (default) | Arducam Mini 2MP Plus, classifier on, secure element off | 68,956 B | 1,342,993 B |
| `testpattern` | No camera: ten embedded 320x240 JPEGs at about 10 fps, to check WiFi, the viewer and a phone on a bare board | 68,956 B | 1,403,325 B |
| `camera-se` | `camera` plus the read-only ATECC608A probe | 68,988 B | 1,345,749 B |
| `camera-noml` | `camera` without the classifier: no TFLM, no model, 115,848 bytes more heap; `/api/classify` answers 404 | 65,304 B | 942,757 B |

Measured on 2026-11-13 from `pio run` output (branch `mqtt-bearssl`). RAM is
static `.data` + `.bss` out of 327,680 bytes; the heap figures come only
from the boot log (see *RAM*). Flash is the app image out of a
1,966,080-byte OTA slot (48–71 %). The classifier adds 3,652 bytes of static
RAM and 400,236 bytes of flash (`camera` against `camera-noml`); 306,952 of
those are the model. MQTT over BearSSL adds 16,720 bytes of static RAM to
`camera` against master's mbedTLS build (52,236 B, 1,358,421 B), whose TLS
memory was heap instead (*Cloud (MQTT over TLS)*).

## WiFi credentials

```sh
cp firmware/include/secrets.example.h firmware/include/secrets.h   # git-ignored
$EDITOR firmware/include/secrets.h
```

`config.h` includes `secrets.h` only if it exists, so the firmware builds
without it and then runs its own access point only.

- With a STA SSID set, the bin joins that network, waiting up to
  `SMARTBIN_WIFI_STA_TIMEOUT_S` (15 s). With a password it accepts only WPA2
  or newer (the core's default minimum).
- If that fails, or no SSID is set, it starts its own access point
  `smartbin-XXXX` (XXXX from the AP MAC) until the next reboot; the viewer is
  then at `http://192.168.4.1/`.
- An empty AP password gives an **open** AP, and the log shows a large
  warning. 1–7 characters fail the build.
- Once joined, a dropped STA link is retried: the core's own auto-reconnect,
  plus `WiFi.reconnect()` every 10 s because the core gives up after some
  disconnect reasons. It does not fall back to AP.
- mDNS answers `smartbin.local` and advertises `_http._tcp`. Some phones,
  older Android ones in particular, do not resolve `.local`; use the IP.
- Nothing is written to flash (`WiFi.persistent(false)`).

## Options

Every option is a `#define` in [`include/config.h`](include/config.h),
with its default and why. Override any of them in `platformio.ini`, e.g.

```ini
[env:camera]
build_flags = -DSMARTBIN_FRAME_WIDTH=640 -DSMARTBIN_STREAM_MAX_CLIENTS=3
```

The main ones: frame width (320, 640, 800, 1600) and JPEG quality, frame
buffer size, stream viewer cap (2) and send timeout (5 s), the WiFi
settings above, pins and bus clocks, `SMARTBIN_SE_ENABLE` /
`SMARTBIN_SE_I2C_ADDR`, `SMARTBIN_CLASSIFIER_ENABLE` (1 by default; with
0, also drop ESP_TF from `lib_deps`, as `camera-noml` does),
`SMARTBIN_HTTP_ENABLE` (0 by default) and `SMARTBIN_MQTT_TLS_VERIFY` (0 by
default; see *Cloud (MQTT over TLS)*). Bad values fail the build with a message naming the
option: hostname, SSID and password lengths, an unknown width, a quality
outside 0–63, a buffer size that is not a multiple of 4, viewers outside
1–8, an SE address outside 0x08–0x77, and an I2C clock above 100 kHz with
the SE built in (each checked to fire on 2026-11-07).

## Pins

Classic ESP32 DevKitC, everything at 3.3 V:

| Signal | GPIO | Notes |
|---|---|---|
| SPI SCLK / MISO / MOSI | 18 / 19 / 23 | Arduino's `SPI` (VSPI), 8 MHz |
| Camera CS | 5 | |
| I2C SDA / SCL | 21 / 22 | camera SCCB, and the ATECC608A when fitted; 100 kHz |

The core always enables the internal I2C pull-ups; they are weak, so
external 4.7 kΩ pull-ups are better. GPIO 34–39 are input only and GPIO 6–11
belong to the flash.

## How it works

`setup()` in `src/main.cpp` runs: SPI and Wire, the SE probe (`camera-se`
only), the frame buffers and the capture task, WiFi, mDNS, HTTP, and last
the classifier.

- **Capture** (`src/frames.cpp`): one task is the only caller of the camera
  (`src/arducam.cpp`, or `src/testpattern.cpp` in that env). Init is retried
  every 5 s; 5 failed captures in a row put the camera in the error state
  and re-initialise it, except for frames that do not fit the buffer. Two
  buffers of `SMARTBIN_FRAME_BUF_SIZE` (16 KiB at 320x240) are allocated
  before WiFi starts. A viewer holds a reference while it sends a frame and
  the task never overwrites a held buffer, so a slow viewer pauses capture
  for at most its send timeout.
- **HTTP** (`src/http.cpp`, only with `SMARTBIN_HTTP_ENABLE=1`): plain lwIP sockets on port 80. `loop()`
  accepts each connection and answers `/`, `/capture`, `/api/status` and
  `POST /api/classify` itself; any other method gets `405`. `/stream` gets a task per viewer, up to the cap, so an open stream
  never blocks the other endpoints. Arduino's `WebServer` serves one client
  at a time, and the core's `esp_http_server` (IDF 4.4) cannot hand a
  request to another task, hence raw sockets.
- **Status** (`src/status_json.cpp`): built with `snprintf`, no JSON
  library, host-tested. Extra fields: `device.min_free_heap`,
  `device.largest_free_block` (internal RAM), `camera.frame_buf_bytes`,
  `camera.frame_buf_psram`, `classifier.arena_used_bytes`. The
  `POST /api/classify` body is built the same way.
- **Classifier** (`src/classifier.cpp`, `src/bilinear.cpp`, `model/`): see
  *Classifier* below.
- **MQTT** (`src/main.cpp`): telemetry to the cloud broker over TLS, from
  `loop()`; see *Cloud (MQTT over TLS)*.
- **Secure element** (`src/se.cpp`, `src/se_proto.c`, env `camera-se`):
  wakes the chip, finds its address and reads Info and the config zone;
  nothing else. See [`../docs/security.md`](../docs/security.md).
- `www/index.html` and, in `testpattern`, `testpattern/*.jpg` are embedded
  with `board_build.embed_files`.

## Classifier

`POST /api/classify` (contract in [`../docs/API.md`](../docs/API.md)) runs
the trash/recyclable model from [`../tinyML/`](../tinyML/README.md) on the
bin. It is built in when `SMARTBIN_CLASSIFIER_ENABLE` is 1, the default,
which is every env except `camera-noml`. One request, in `loop()`:

1. Wait for the first frame captured **after** the request, at most
   `SMARTBIN_CAPTURE_TIMEOUT_MS` + 0.5 s. If none arrives, the answer is
   `503 no frame yet`, or `camera error` while the camera is in its error
   state.
2. Decode the JPEG with the core's `esp_jpg_decode()` (esp32-camera's copy
   of ChaN's TJpgDec, from the core's prebuilt `libesp32-camera.a`), one MCU
   at a time. Each MCU goes straight into `src/bilinear.cpp`, which keeps
   only the source rows the resize still needs: a ring of 17 rows of 96 × 2
   pixels, 11,400 bytes with its tables. It writes each finished row of the
   96x96 int8 input tensor. There is no full-frame RGB buffer. The
   arithmetic is TensorFlow's bilinear resize of the whole frame
   (half-pixel centres), then the quantisation of `tinyML/train.py`, with
   the same float32 rounding; the host tests check it bit for bit.
3. Release the frame, so capture and the stream viewers go on while the
   model runs.
4. Run the model. The output is dequantised with its own tensor's
   parameters (`(q + 128) / 256` for this model), and 0.5 or more means
   `trash`.

While a classification runs, `loop()` accepts no connections, so `/`,
`/capture` and `/api/status` wait (API.md says so). Open streams keep going.

### Model

`model/trash_classifier.tflite` is a copy of
`tinyML/output/epochs25/trash_classifier.tflite`. `model/model_info.h`
records where it came from, its size (306,952 bytes) and its SHA-256
(`440f054fdbac4d6b…5bece19c9f`). To swap in another model, in one step:

```sh
python3 firmware/model/update_model.py tinyML/output/trash_classifier.tflite
pio run -d firmware
```

The firmware embeds the file in flash, 16-byte aligned (`.incbin` in
`classifier.cpp`), and checks it at boot before using it:

- the SHA-256 against `model_info.h` (`ESP_ERR_INVALID_CRC`);
- the flatbuffer schema version (`ESP_ERR_INVALID_VERSION`);
- an int8 1×H×W×3 input and one int8 output (`ESP_ERR_NOT_SUPPORTED`).

A model with other layers may need other ops: `AllocateTensors` then fails
with TFLM's message (`ESP_FAIL`). It may also need a bigger arena (see
*Memory*). Both are constants at the top of `classifier.cpp`.

### Runtime

ESP_TF 2.1.1 (`nickjgniklu/ESP_TF`; licences in
[`third_party/THIRD_PARTY.md`](third_party/THIRD_PARTY.md)) packages the
TensorFlow Lite Micro and ESP-NN sources of Espressif's esp-tflite-micro
(those of v1.2.0 to v1.3.2) as an Arduino library. It was chosen because it
builds on core 2.0.17 as it is and brings ESP-NN for the classic ESP32. The
alternatives fell short: `tflm_esp32` ships prebuilt for the ESP32-S3 only,
and `TensorFlowLite_ESP32` has no ESP-NN and its repository is gone.

`-DESP_NN -DCONFIG_NN_OPTIMIZED` select ESP-NN. On the classic ESP32, which
has none of the S3's vector instructions, that means:

- ESP-NN's plain-C optimised kernels for convolution and depthwise
  convolution (`esp_nn_conv_s8_opt`, `esp_nn_depthwise_conv_s8_opt`, both
  linked);
- its plain C kernels for fully connected, add and mul;
- TFLM's reference kernels for mean and logistic.

ESP_TF's own tests are on an ESP32-S3 with core 3.x. This combination,
classic ESP32 with core 2.0.17, builds but has never run.

The op resolver registers exactly the model's seven ops: MUL, ADD, CONV_2D,
DEPTHWISE_CONV_2D, MEAN, FULLY_CONNECTED, LOGISTIC. That is MobileNetV1 0.25
with its rescaling front and a sigmoid head. The list was read from the
model file. A host build of the same ESP_TF sources allocates and runs the
model with exactly these.

### Memory

Measured on 64-bit Linux with a host build of the same ESP_TF sources, not
on the board:

| What | Bytes | Notes |
|---|---|---|
| Tensor arena, non-persistent part | 73,728 | exactly what TFLM's memory plan needs; one byte less fails `AllocateTensors` |
| Tensor arena, persistent part | 30,720 | 29,792 used on the host; pointers are half the size on the ESP32, so it should need less there (estimate) |
| Resize rows and tables | 11,400 | `bilinearWorkBytes(96, 96)` |
| **Heap taken at boot** | **115,848** | |
| Static RAM | +3,652 | 3,100 of it the JPEG decoder's work area inside esp32-camera |

TFLM's `arena_used_bytes` was 103,520 on the host. The board reports its own
value in the boot log and in `/api/status`.

How the memory is allocated, and why:

- **Once, at the end of `setup()`**, after WiFi, mDNS and HTTP have taken
  theirs, so what remains is known. Taking it earlier, or as a static
  array, would take it from WiFi instead, which fails harder, and a static
  array can never be given back.
- **In separate blocks** (73,728, 30,720 and 11,400 bytes) instead of one
  of 104 KB or more. The classic ESP32's heap is split into regions, and its
  largest free block is often under 100 KB (estimate).
- **Only if enough stays free afterwards**: at least
  (1 + `SMARTBIN_STREAM_MAX_CLIENTS`) × 16 KiB, which is 32 KiB with the
  default one viewer (48 KiB with two). That covers each viewer's 4 KiB task and its TCP and
  WiFi buffers, plus as much again for the other requests. 16 KiB per viewer
  is an estimate; see *RAM*.
- Otherwise it frees everything, logs why with the heap figures, and
  reports `"ready": false, "error": "ESP_ERR_NO_MEM"`. `/api/classify` then
  answers `503 classifier error`, and the rest of the bin works as before.
- A classification allocates nothing.

**It is tight.** The first boot on the owner's board (2026-11-11, with
2 × 32 KiB frame buffers and two viewers) had 119,736 bytes free after HTTP
start, largest block 110,580, and the classifier failed with
`ESP_ERR_NO_MEM`: it needs 115,848 bytes plus the reserve. So the defaults
changed: frame buffers 2 × 16 KiB (the camera's frames are 3.4–8.0 KB) and
one viewer. By that log, about 152 KB should then be free after HTTP start,
leaving about 36 KB after the classifier against the 32 KiB reserve
(arithmetic, not measured; STA and AP mode may differ). If the boot log
still says `not ready: ESP_ERR_NO_MEM`:

1. Smaller frame buffers still: `SMARTBIN_FRAME_BUF_SIZE=12288`, if
   `camera.last_frame_bytes` stays well under it and `camera.dropped` does
   not climb.
2. Trim the persistent arena to the `used` figure of a boot where the
   classifier was ready, plus a margin (it was sized from a 64-bit host).
3. `camera-noml`.

Two viewers need about 12 KB more than the new defaults leave; the
persistent arena trim may give that, once a ready boot has measured it.

After a model swap, measure the arena again. If the non-persistent part is
too small, `AllocateTensors` fails, and TFLM's message gives the bytes
missing. If the persistent part is too small, the board crashes in a
kernel's `Prepare` instead. The next boot then reports
`ESP_ERR_INVALID_STATE` (below), and the fix is to raise
`kPersistentArenaBytes`.

### Crash guard

The board may reset by panic or watchdog while `classifierStart()` runs. A
marker in RTC memory survives that reset, so the next boot skips the
classifier and reports `ESP_ERR_INVALID_STATE`; the boot after that tries
again. A model that crashes TFLM therefore cannot cause a boot loop.

### Watchdogs and priorities

These were checked against the core 2.0.17 sdkconfig and `main.cpp`, not on
the board. No change to the task setup was needed.

- `loop()`, which runs the classification, has priority 1 on core 1. The
  task watchdog does not watch core 1's idle task, and the core's loop
  watchdog is off by default. A long classification therefore trips no
  watchdog. Core 0's idle task is watched (5 s, panic), but the
  classification never runs on core 0.
- The capture and stream tasks have priority 2 on either core. They preempt
  the classification, so capture and open streams keep going.
- The interrupt watchdog (300 ms) covers interrupts and critical sections
  only. TFLM runs as an ordinary task.
- `loop()`'s stack is 8 KiB. The largest stack frames on the classifier's
  path are about 200 bytes (from the disassembly), so it should use well
  under that (estimate). Each classification logs how much of that stack
  was never used.

### Serial log

At boot, after the `http:` line, one of:

```text
classifier: ready in <ms> ms: model 306952 bytes (440f054fdbac..., from tinyML/output/epochs25/trash_classifier.tflite), input 96x96x3 int8 (scale 1, zero point -128), arena 104448 bytes, <n> used; heap free <n>, largest block <n>, lowest so far <n>
classifier: not ready: ESP_ERR_NO_MEM: it would leave less than the 49152 bytes kept for 2 stream viewers; heap free <n>, largest block <n>, lowest so far <n>
classifier: not built in (SMARTBIN_CLASSIFIER_ENABLE=0)
```

Per request, one of:

```text
classify: trash 0.8828 (q 98) frame <seq> 320x240 <bytes> bytes; decode <ms> ms, invoke <ms> ms, total <ms> ms; loop stack <n> bytes never used; heap free <n>, largest block <n>, lowest so far <n>
classify: frame <seq> (<bytes> bytes): JPEG decode failed (<reason>)
```

### Not measured

- **On the board, nothing has been measured**: whether the memory fits,
  the decode and invoke times, the loop stack, the persistent arena on a
  32-bit build, and the answers on real frames. ESP_TF's README times only
  the ESP32-S3, whose vector kernels the classic ESP32 lacks.
- **The decoder**: esp32-camera's TJpgDec has its own IDCT and colour
  conversion, while training decoded with TensorFlow (libjpeg). Pixels may
  differ by a few levels. How much that moves the output is not measured.
- **Host check**: the nine validation images
  (`tinyML/dataset/val/`) were decoded with PIL (libjpeg), resized by
  `bilinear.cpp` in 16x8 MCUs, and run through the host build of ESP_TF.
  All nine are correct:
  - recyclable: 0.01953125, 0.1953125, 0.01171875, 0.04296875
  - trash: 0.8828125, 0.53125, 0.921875, 0.96875, 0.98046875

  The second trash image is near the 0.5 threshold.
- **Decoder work area alignment**: esp_jpg_decode()'s 3,100-byte work area
  is a static array with no alignment of its own. TJpgDec needs it on a
  4-byte boundary, or it crashes on its first 16- or 32-bit access. In
  this link it sits at `0x3ffc5fdc`, which is aligned, but another change
  could move it. To check a build:
  `xtensa-esp32-elf-nm .pio/build/camera/firmware.elf | grep ' work\$'`.
  The address must end in 0, 4, 8 or c.

## Cloud (MQTT over TLS)

`src/main.cpp` publishes the bin's telemetry to the cloud broker (EMQX
Cloud, port 8883) with PubSubClient; Node-RED (`nodered/flows.json`)
subscribes. The Wi-Fi and MQTT credentials are typed over Serial
(`PROVISION`) and kept in NVS.

**TLS library: ArduinoBearSSL 1.8.0** (since 2026-11-13; PLAN D12):
`PubSubClient` → `BearSSLClient` → a plain `WiFiClient`, all three static
globals. It replaced the core's `WiFiClientSecure` (mbedTLS) to cut RAM. The
core's prebuilt mbedTLS has `CONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN=16384` with
no asymmetric or dynamic buffers, so a connection holds two ~16.5 KB heap
buffers (~33 KB) for its lifetime, plus what the handshake allocates, all
taken in `loop()` after the classifier has its 115,848 bytes. BearSSL
allocates nothing: its buffers (8,005 B in, 597 B out) and its state are
inside the `BearSSLClient` object, 15,176 bytes in `.bss` (`nm -S`), plus
1,120 bytes for the no-verify engine below. The `camera` build's static RAM
went from 52,236 to 68,948 bytes (+16,712). That memory is gone from the heap
before `setup()` runs, so the classifier's heap check already counts it,
and a connect then needs only lwIP's socket (the heap change on the board
is not measured yet).

**`SMARTBIN_MQTT_TLS_VERIFY`** (`include/config.h`):

- **0, the default: the broker is NOT verified.** The link is encrypted,
  but any server that answers on the broker's name is accepted, so whoever
  can spoof DNS or run the Wi-Fi can read the MQTT username, password and
  telemetry. This is what `setInsecure()` did before, kept so the first
  hardware test measures memory only. ArduinoBearSSL has no switch for it
  (its `setInsecure(SNI::Insecure)` turns off SNI and leaves verification
  on), so `main.cpp` has a small BearSSL X.509 engine that accepts any chain
  and only decodes the server's key with `br_x509_decoder`. The boot log
  says so in a starred line.
- **1**: the chain must end at a trust anchor, be in date and name the
  broker host. The anchors are ArduinoBearSSL's 13 built-in roots
  (`BearSSLTrustAnchors.h`, by subject CN: Amazon Root CA 1, Baltimore
  CyberTrust Root, COMODO RSA Certification Authority, DigiCert Global Root
  CA, DigiCert Global Root G2, DigiCert High Assurance EV Root CA, Entrust
  Root Certification Authority, GeoTrust Primary Certification Authority -
  G3, GlobalSign Root CA, Go Daddy Root Certificate Authority - G2, ISRG
  Root X1, Microsoft RSA Root Certificate Authority 2017, VeriSign Class 3
  Public Primary Certification Authority - G5) plus `include/mqtt_ca.h` if
  that file exists.
  Which root the broker uses is not checked here. To add it:
  1. Get the broker's CA certificate as PEM (EMQX Cloud's console offers
     the CA file for its TLS endpoint), or see where the chain ends with
     `openssl s_client -connect <host>:8883 -servername <host> -showcerts`.
     If it ends at one of the 13 above, there is nothing to add.
  2. Convert it with BearSSL's `brssl` tool (bearssl.org source; `make`
     builds `build/brssl`): `brssl ta broker-ca.pem > firmware/include/mqtt_ca.h`
  3. Rename its symbols so they do not clash with the built-in table:
     `sed -i 's/\bTA/MQTT_CA_TA/g' firmware/include/mqtt_ca.h` (gives
     `MQTT_CA_TAs` and `MQTT_CA_TAs_NUM`, which `main.cpp` expects).
  4. Build with `-DSMARTBIN_MQTT_TLS_VERIFY=1`. The boot log says
     `MQTT: TLS verifies the broker: 13 built-in roots + 1 from mqtt_ca.h`.
     The file holds only a public certificate, so it can be committed.

**Time.** SNTP (`configTime`, `SMARTBIN_NTP_SERVER_1`/`_2`) starts once
Wi-Fi is up, and `ArduinoBearSSL.onGetTime` reads the clock, returning 0
until it is past 2026-01-01. With verification on, no connect is tried
until then (`MQTT: waiting for the SNTP time ...`, once); certificate dates
cannot be checked without it.

**Buffer sizes.** `BEAR_SSL_CLIENT_IBUF_SIZE` (default 8,005) and
`BEAR_SSL_CLIENT_OBUF_SIZE` (597) are `#ifndef`-guarded in
`BearSSLClient.h`. If the broker sends records larger than about 8 KB (the
log says `TOO_LARGE`), raise the input buffer to the TLS maximum, 16384 + 325:

```ini
[env:camera]
build_flags = ${env.build_flags} -DBEAR_SSL_CLIENT_IBUF_SIZE=16709
```

That costs 8,704 more bytes of static RAM. Set it in `build_flags`, never
in `build_src_flags` or `config.h`: the library and `main.cpp` must agree
on the size of the object, and a mismatch corrupts memory without an error.
BearSSL also asks the broker for small records by itself:
`br_ssl_engine_set_buffers_bidi()` (`bearssl/ssl_engine.c`) takes the
largest power of two from 512 to 16384 (8192 excluded) that fits both
buffers, and the ClientHello code (`bearssl/ssl_hs_client.c`, compiled from
BearSSL's `ssl_hs_client.t0`) sends the RFC 6066 max_fragment_length
extension whenever that is under 16384. With the 597-byte output buffer it
is 512 bytes, whatever the input buffer. Checked on 2026-11-13 by building
the library's BearSSL sources on the host and dumping the ClientHello: code
1 (512 bytes) with the defaults and with a 16,709-byte input buffer; no
extension only when both buffers allow 16 KB. A broker that honours it
sends records of at most 512 bytes; one that ignores it may send up to
16 KB, and a record that does not fit fails with `TOO_LARGE`. Which kind
EMQX Cloud is, is not known.

**Other choices.**

- Each attempt (TLS handshake and CONNACK) is capped at 10 s, and the
  handshake yields while it waits for the broker: BearSSL polls the socket
  with no timeout and no yield of its own, so the TCP socket class under it
  (`TcpForTls`) adds both. The TCP connect has the core's own 3 s timeout.
- `ARDUINO_BEARSSL_DISABLE_TLS_CLOSE` (`platformio.ini`): `stop()` closes
  the socket without waiting, untimed, for the broker's `close_notify`.
- SNI is always sent (cloud brokers route on it).
- BearSSL is TLS 1.0–1.2; it has no TLS 1.3.
- Entropy: ArduinoBearSSL seeds BearSSL from `random()`, which is the
  ESP32's hardware RNG (`esp_random()`) while Wi-Fi is on.
- The handshake runs on the `loop()` task's 8 KiB stack. From GCC's
  `-fstack-usage` frames summed along the deepest call chain found (an
  ECDHE_RSA signature check; `br_rsa_i15_public` alone takes 2,288 bytes),
  it should need about 4.3 KB, leaving about 3.5 KB (estimate; the log
  prints the real figure). If the board instead panics with
  `Stack canary watchpoint triggered (loopTask)`, add
  `SET_LOOP_TASK_STACK_SIZE(12 * 1024);` at file scope in `main.cpp` (a
  core macro; the extra stack comes out of the heap).

**Telemetry** (topic `iot/<TEAM_ID>/telemetry`, QoS 0, not retained): one
JSON object per message, sent every `PERIOD_MS` (5 min) and on each bin
event. Since 2026-11-13 it ends with `event`, and a failed classification
adds why:

```json
{"seq":42,"distance_cm":8.53,"item_detected":true,"led_on":false,"classification":"trash","trash_probability":0.8828,"rssi":-61,"uptime_s":420,"event":"classification_complete"}
{"seq":43,"distance_cm":8.47,"item_detected":true,"led_on":false,"classification":"unknown","trash_probability":0.0000,"rssi":-61,"uptime_s":431,"event":"classification_complete","classify_error":"NOT_READY","classify_error_detail":"ESP_ERR_NO_MEM"}
```

- `event`: `heartbeat` (the periodic message), `item_detected`,
  `classification_complete`, `item_removed`, or `manual` (Serial `PUB`).
- `classify_error`: only after a failed classification, until the item is
  removed: `NOT_READY`, `CAMERA_ERROR`, `NO_FRAME`, `FAILED` (the
  classifier's `ClassifyError`), or `DISABLED` in a build without the
  classifier. With `NOT_READY`, `classify_error_detail` is the classifier's
  own reason (`ESP_ERR_NO_MEM`, `ESP_ERR_INVALID_STATE`, ...).
- The other fields are unchanged. `classification` and `trash_probability`
  hold the current item's result until it is removed (`"unknown"` and 0
  otherwise), so only `classification_complete` marks a new prediction.
  `distance_cm` is -1 when nothing is in range.
- The longest message is 277 bytes; the JSON buffer is 384 bytes and
  PubSubClient's 512 (topic and header included: 301). A message that does
  not fit is logged and not sent.

**Dashboard** (`nodered/flows.json`, tab "147 Smart Bin cloud dashboard",
`http://localhost:1880/dashboard/147smartbin`, Dashboard 2): the
Classification text, Trash Probability gauge and Trash Probability History
chart update only on a prediction (`classification_complete` with a class),
so they keep the last one across heartbeats and removals; the text gives
its time, or `no prediction (NOT_READY: ESP_ERR_NO_MEM)` and the like when
it failed. Messages without `event` (older firmware) never update them.
The Distance gauge ignores -1, and a Distance text says `no reading`. To
check the widgets without the board, click the inject nodes on that tab:
**Test: fake prediction** (trash, 88.28 %), **Test: failed
classification** and **Test: item removed** (the prediction must stay).
Then put a real item in front of the board and watch for a new point on
the chart.

**First hardware run.** Build and flash `camera` (`pio run -d firmware -t
upload`, then `pio device monitor -b 115200`) and look for:

```text
MQTT: *** TLS does NOT verify the broker (SMARTBIN_MQTT_TLS_VERIFY=0) ***
MQTT: TLS by BearSSL, 15176 bytes of static RAM (input buffer 8005, output 597)
heap after HTTP disabled: <free> bytes free, largest block <n>, lowest so far <n> (internal RAM)
=== HEAP AFTER ALL CLASSIFIER ALLOCATIONS ===   (then Free / Largest / Reserve required)
classifier: ready in ... | classifier: not ready: ESP_ERR_NO_MEM: ...
time: SNTP started (pool.ntp.org, time.nist.gov)
MQTT: attempt 1: connecting to <host>:8883 as smartbin-<id>
heap before MQTT connect: <free> bytes free, largest block <n>, lowest so far <n> (internal RAM)
MQTT: connected in <ms> ms
heap after MQTT connect: ...
loop stack: <n> of 8192 bytes never used (after the first TLS handshake)
```

- **Memory**: the drop from `heap before MQTT connect` to `heap after MQTT
  connect`, and `lowest so far`, against the ~33 KB plus handshake that
  mbedTLS took. A small drop is the point of this change.
- **The classifier**: the 16,712 bytes now come out of the heap before its
  check. By the arithmetic in *Classifier* → *Memory* (about 36 KB left
  after it, before this change) it may now fall under its 32 KiB reserve
  and report `not ready: ESP_ERR_NO_MEM` while MQTT works (estimate). The
  reserve is sized for stream viewers, which are off with HTTP off;
  lowering it for that case is a classifier change for a later decision.
- **On failure**: `MQTT: connect failed after <ms> ms: <PubSubClient
  state>`, then one of
  - `TLS: not started: the TCP connect failed ...`: DNS, network or port;
  - `TLS: BearSSL error 6 TOO_LARGE ...`: a record bigger than the input
    buffer; raise it (above);
  - `TLS: BearSSL error 62 X509_NOT_TRUSTED ...` (verification on): add
    the broker's CA; `54 X509_EXPIRED`: check the clock; `56
    X509_BAD_SERVER_NAME`: the host name;
  - `TLS: BearSSL error 256+n RECV_FATAL_ALERT`: the broker aborted with
    TLS alert n (40 handshake_failure, 112 unrecognized_name);
  - `TLS: attempt cut off at the 10000 ms limit` with `31 IO`: the broker
    went quiet mid-handshake.
- A dropped connection logs `MQTT: connection lost: <state>` and BearSSL's
  error if it has one.

## Flash

Partition table: the core's **`min_spiffs.csv`**: two OTA app slots of
1,966,080 bytes (1.875 MB) each, a 128 KB SPIFFS we do not use, and a 64 KB
core dump partition (the core's build writes core dumps to flash).

Why this one: the firmware uses no filesystem (the page is embedded), so
the 1.375 MB SPIFFS of the core's `default.csv` would be dead space, while
its 1,310,720-byte slots would already be 92 % full with the camera build
(1,205,921 bytes, the classifier's model included). `min_spiffs.csv` leaves
39 % of each slot free for later work such as TLS. Both tables keep two OTA slots, so adding OTA later needs
no re-partitioning. There is no OTA code yet; a serial flash writes the
app to `app0`.

## RAM

Measured: 68,956 bytes of static data (`camera`; 65,304 in `camera-noml`),
15,176 of them the `BearSSLClient` object (MQTT's TLS, *Cloud (MQTT over
TLS)*). Everything else here is an estimate until the board runs. The boot log prints the internal heap
(free, largest free block, lowest so far) at boot, after the frame buffers,
after WiFi start, after HTTP start (or "HTTP disabled"), and before and
after each MQTT connect; `/api/status` carries the same figures when HTTP
is on, and the capture task and each stream task log how much of their
stack was never used.

What takes the heap: the core's 8 KiB `loop()` task (before `setup()`),
then the two frame buffers (2 × 16 KiB by default), a 4 KiB capture task,
WiFi, lwIP and mDNS, PubSubClient's 512-byte buffer, and per viewer a 4 KiB task plus TCP and WiFi buffers
while a frame is in flight (about 10–15 KB, an estimate from lwIP's
5,760-byte `TCP_SND_BUF`). Last in `setup()`, the classifier takes
115,848 bytes in three blocks, or nothing (see *Classifier*). Once `setup()`
is done, nothing our code allocates is larger than a 4 KiB task stack; the
MQTT connection's TLS state is static, and its TCP socket is lwIP's. The ESP-IDF version's estimate of
about 80–130 KB free after start-up is a starting point, not a measurement.
At 800x600 and above the 64 KiB buffers are unlikely to leave enough room
without PSRAM (estimate).

If the buffers cannot be allocated, the log names the largest free block,
`/api/status` shows `ESP_ERR_NO_MEM`, and everything else keeps running.

## Host tests

```sh
python3 firmware/test_host/run.py        # Windows: py firmware\test_host\run.py
```

A stdlib-only Python script and a host compiler: `$CC`/`$CXX` if set, else
gcc/g++, else clang/clang++ (MSVC `cl` is not supported). Warnings are
errors (`-Wall -Wextra -Werror`). ASan and UBSan are on when the compiler
can build and run a small probe with them; otherwise the tests run without
them and the script prints why (`--no-sanitizers` forces that path). The
JSON is parsed with Python's `json`. Covers `se_proto.c` (CRC, packet
builder, the read-only whitelist exhaustively, response checks, config
parsing, variant guess), `status_json.cpp` (exact strings, escaping, the
three `se` shapes, the `classifier` shapes, the classify body, overflow,
worst-case sizes, the API keys) and `bilinear.cpp`. For the resize, the
script compares the int8 output byte for byte with its own Python version
of TensorFlow's bilinear formula in float32. It uses noise images of
320x240, 640x480 and 100x75 (no multiple of an MCU), fed in 16x8 and 16x16
MCUs in decoder order and shuffled within each band, with the model's
quantisation and another one that rounds off-grid and clamps. A self-test
checks the refusals (bad sizes, blocks outside the frame, a ring overrun).
On 2026-11-11: 595 + 298 checks, 9 status and 3 classify documents, and
12 resize cases, all passing on Linux with gcc 15.2 and clang 21.1
(sanitizers on) and with gcc and `--no-sanitizers`. Not yet run on Windows
or macOS.

## Windows

Not yet tested on Windows. The commands above are the same there; what
differs:

- **PlatformIO**: the PlatformIO IDE extension for VS Code, or PlatformIO
  Core from the official installer script (`get-platformio.py`). Either
  puts `pio.exe` in `%USERPROFILE%\.platformio\penv\Scripts\`; add that
  folder to `PATH` to run `pio` in cmd or PowerShell (the extension's own
  PlatformIO terminal has it already).
- **WiFi credentials**: in cmd,
  `copy firmware\include\secrets.example.h firmware\include\secrets.h`;
  in PowerShell, `Copy-Item` with the same two paths. Then edit the copy.
- **Serial port**: upload and monitor find the board's COM port
  themselves. With more than one port, name it:
  `pio run -d firmware -t upload --upload-port COM5`,
  `pio device monitor -b 115200 -p COM5`. `pio device list` shows the ports.
- **USB-UART driver**: DevKitC boards carry either a Silicon Labs CP210x or
  a WCH CH340. In Device Manager, under *Ports (COM & LPT)*, the board
  shows as "Silicon Labs CP210x USB to UART Bridge (COM5)" or "USB-SERIAL
  CH340 (COM5)". If it sits under *Other devices* with a warning sign
  instead, its driver is missing: *Properties > Details > Hardware Ids*
  reads `VID_10C4` for a CP210x (Silicon Labs' CP210x VCP driver) or
  `VID_1A86` for a CH340 (WCH's CH341SER driver).
- **Host tests**: `py firmware\test_host\run.py`, or PlatformIO's own
  `%USERPROFILE%\.platformio\penv\Scripts\python.exe` in place of `py`.
  They need gcc on `PATH`: MSYS2's UCRT64 gcc
  (`pacman -S mingw-w64-ucrt-x86_64-gcc`, then add `C:\msys64\ucrt64\bin`
  to `PATH`), or run them in WSL. MinGW gcc has no ASan, so expect the
  tests to run without sanitizers there, with a line saying so.
- **Paths** (a precaution, not verified here): spaces or non-ASCII
  characters in the project path, or in the user folder where PlatformIO
  keeps its toolchains, are a known source of trouble for ESP32 toolchains
  on Windows. A short plain path such as `C:\src\147-smart-bin` avoids
  them; `PLATFORMIO_CORE_DIR` moves PlatformIO's folder.
- **Line endings**: `.gitattributes` makes Git check text files out with LF
  on every OS, so a Windows checkout embeds the same `www/index.html`.

## Not verified yet

- Boot on the board, and the heap and stack figures the log prints.
- WiFi: STA join, AP fallback, the 10 s reconnect, on real networks.
- mDNS on real networks and phones.
- Camera capture: the ArduChip and OV2640 over the Arduino SPI and Wire
  drivers, the SPI clock, frame sizes and rate.
- Phone playback of `/stream` in iOS Safari and Android Chrome (PLAN D2),
  slow and vanishing clients, and the viewer cap.
- The SE probe on a real ATECC608A (the chip is not fitted).
- The classifier on the board: whether its memory fits, the decode and
  invoke times, the loop stack, and its answers on real frames (see
  *Classifier*, "Not measured").
- MQTT over BearSSL: the handshake with EMQX Cloud, the heap and stack
  figures, the handshake time, whether the broker honours
  max_fragment_length, `SMARTBIN_MQTT_TLS_VERIFY=1` against the real
  broker, and SNTP on the venue's network (see *Cloud (MQTT over TLS)*).
- The dashboard changes in `nodered/flows.json` have not been loaded into
  Node-RED. Checked on 2026-11-13 without it: the file parses, every wire
  and reference points at an existing node, and the processing function,
  run under Node.js 22 against a sample of each event type (a failed
  classification and `distance_cm` -1 included) and the three test
  payloads, gives the expected widget updates. How Dashboard 2 draws the
  -100..-30 dBm gauge is unchecked.
- `pio run -t upload` and `pio device monitor` themselves.
- Anything on Windows (build, upload, monitor, host tests), and the host
  tests on macOS.
