# smartbin firmware (PlatformIO + Arduino-ESP32)

Firmware for the smart bin's ESP32. An ultrasonic sensor notices an item;
the bin turns its LED on, classifies the camera's next frame as trash or
recyclable on the board, and publishes the result, and a
heartbeat every 5 minutes, to a cloud MQTT broker over TLS (*Item
detection*, *Cloud (MQTT over TLS)*). A Node-RED dashboard shows it. The
MQTT topics and payload, and the HTTP API, are in
[`../docs/API.md`](../docs/API.md).

The HTTP server (viewer page, MJPEG stream, snapshots, status, classify
button) is still in the code but **off by default since 2026-11-13**: it
exists only in a build with `-DSMARTBIN_HTTP_ENABLE=1`. Without PSRAM there
is not enough heap for it next to the classifier and MQTT (*Classifier* →
*Memory*). The Wi-Fi and MQTT credentials are typed over Serial on the
first boot (*Provisioning over Serial*).

**Status (2026-11-13): builds; MQTT over BearSSL has not run on hardware.**
All four envs build with no warnings from our files, and the host tests
pass. The owner's board was flashed with an earlier build on 2026-11-11: it
booted, found the OV2640, and the classifier ran out of memory
(*Classifier* → *Memory*). This branch has not run on an ESP32, a phone or
a real network yet, and the collaborator's commits (ultrasonic sensor, LED,
MQTT, Serial provisioning) record no hardware results; see *Not verified
yet* at the end.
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

Add `-e <env>` to `upload` to flash another env. On the first boot the bin
stops and asks for the Wi-Fi and MQTT credentials in the serial monitor
(*Provisioning over Serial*). With `SMARTBIN_HTTP_ENABLE=1`, near its end
the boot log prints the address to open, for example
`ready: http://smartbin.local/ or http://192.168.1.50/`; the default build
has no such line and nothing to open. On Windows, see *Windows* below.

The firmware builds with PlatformIO only (output in `firmware/.pio/`). The
ESP-IDF output paths (`firmware/build/`, `firmware/managed_components/`,
`firmware/sdkconfig`, `sdkconfig.old`, `dependencies.lock`) are
git-ignored and unused; ESP-IDF or its VS Code extension may recreate them
locally. They were purged from the history on 2026-11-14, and a1003a8
added the ignore rules.

## Envs

| Env | What | RAM (static) | Flash (app) |
|---|---|---|---|
| `camera` (default) | Arducam Mini 2MP Plus, classifier on, secure element off | 68,964 B | 1,343,233 B |
| `testpattern` | No camera: ten embedded 320x240 JPEGs at about 10 fps, to check WiFi, the viewer and a phone on a bare board (the viewer only with `-DSMARTBIN_HTTP_ENABLE=1`) | 68,956 B | 1,403,437 B |
| `camera-se` | `camera` plus the read-only ATECC608A probe | 68,996 B | 1,345,981 B |
| `camera-noml` | `camera` without the classifier: no TFLM, no model, 115,848 bytes more heap; telemetry says `classify_error` `DISABLED`, and `/api/classify` (HTTP on) answers 404 | 65,304 B | 942,889 B |

Measured on 2026-11-13 from `pio run` output (branch `mqtt-bearssl`). RAM is
static `.data` + `.bss` out of 327,680 bytes; the heap figures come only
from the boot log (see *RAM*). Flash is the app image out of a
1,966,080-byte OTA slot (48–71 %). The classifier adds 3,660 bytes of static
RAM and 400,344 bytes of flash (`camera` against `camera-noml`); 306,952 of
those are the model. This branch adds 16,728 bytes of static RAM to
`camera` against master's mbedTLS build (52,236 B, 1,358,421 B), 15,176 of
them the BearSSL object whose TLS memory was heap before (*Cloud (MQTT over
TLS)*).

## WiFi

The hotspot's SSID and password come from NVS, typed over Serial
(*Provisioning over Serial*). `setup()` does not reach WiFi until they are
stored.

- The bin joins in STA mode only, waiting up to
  `SMARTBIN_WIFI_STA_TIMEOUT_S` (15 s). With a password it accepts only
  WPA2 or newer (the core's default minimum). Until 2026-11-13 the join
  used AP+STA, which also started the driver's own soft AP: an open
  `ESP_XXXXXX` network unless an AP configuration was stored in NVS (from
  the core's sources; not seen on the board).
- If the join fails, it starts its own access point `smartbin-XXXX` (XXXX
  from the AP MAC; channel 6, up to 4 stations) until the next reboot. With
  HTTP on, the viewer is then at `http://192.168.4.1/`; with HTTP off
  (the default) nothing but mDNS answers there, and MQTT waits for the
  hotspot. It runs AP+STA, so it keeps retrying the hotspot every 10 s.
  Each retry scans all channels, and once it joins, the access point moves
  to the hotspot's channel (one radio).
- The AP password is `SMARTBIN_WIFI_AP_PASSWORD`, empty by default, which
  gives an **open** AP; the log then shows a large warning (whose "watch
  the camera" applies only with HTTP on). 1–7 characters fail the build.
  Set it in `include/secrets.h` (below) or with `-D`.
- Once joined, a dropped STA link is retried: the core's own auto-reconnect,
  plus `WiFi.reconnect()` every 10 s because the core gives up after some
  disconnect reasons. It does not fall back to AP.
- mDNS answers `smartbin.local` and advertises `_http._tcp` on port 80
  (TXT `path=/`, `stream=/stream`). It does so with HTTP off too, so the
  advertised service then does not answer. Some phones, older Android ones
  in particular, do not resolve `.local`; use the IP.
- The WiFi driver writes nothing to flash (`WiFi.persistent(false)`). The
  only flash writes are the credentials `PROVISION` saves and `FORGET`
  erases.

`include/secrets.h` (git-ignored) predates the Serial provisioning.
`config.h` still includes it if it exists, and its comments, like
`platformio.ini`'s, still say WiFi credentials go there; that is out of
date. Of the three lines in `secrets.example.h` only
`SMARTBIN_WIFI_AP_PASSWORD` still matters. `SMARTBIN_WIFI_STA_SSID` and
`SMARTBIN_WIFI_STA_PASSWORD` are no longer used to join: the firmware only
checks their lengths at build time, and with HTTP on `/api/status` reports
`SMARTBIN_WIFI_STA_SSID` (empty by default) as `wifi.ssid` in STA mode, not
the network the bin joined.

```sh
cp firmware/include/secrets.example.h firmware/include/secrets.h   # git-ignored
$EDITOR firmware/include/secrets.h      # keep SMARTBIN_WIFI_AP_PASSWORD
```

## Provisioning over Serial

The Wi-Fi and MQTT credentials are typed into the serial monitor and kept
in the board's NVS flash with `Preferences`, never in the source. This is
the collaborator's code (337fb95), from the course's Lab 5 template (PLAN
D15). Use `pio device monitor -b 115200`: a line ends at LF and CR is
ignored, so its default CRLF works, but a CR-only line ending would never
end a line. The bin does not echo what you type; add `--echo` to see it.

**At boot**, after the frame buffers, the log says `=== Smart Bin MQTT
Setup ===` and `Type PROVISION or FORGET within 3 seconds...`, and waits
3 s for one line:

- `PROVISION`: ask for all five values (below), save them, go on booting.
- `FORGET`: erase the namespace. With nothing stored, the prompts follow
  at once.
- Nothing, or anything else: load the stored values. The log prints
  `SSID: <ssid>`, `MQTT credentials loaded from NVS.` and the values, with
  the passwords shown only as their length (`********  (12 characters)`).

**With no stored credentials, `setup()` stops at the prompts and waits for
input with no timeout.** "Stored" means a non-empty Wi-Fi SSID, MQTT host
and MQTT username. A bin that was never provisioned, or was told `FORGET`,
therefore does not boot unattended: it needs someone at a serial terminal.
The log then says `MQTT credentials missing.` (it says that after
`PROVISION` too) and asks, in this order:

```text
Wi-Fi SSID:
Wi-Fi password (leave empty for an open network):
MQTT host (HiveMQ Cluster URL, e.g. abc123.s1.eu.hivemq.cloud):
MQTT username:
MQTT password:
```

The SSID, host and username are asked again until they are not empty, and
each answer is cut at 96 characters. **The host prompt's "HiveMQ" is left
from the lab template**: the broker is EMQX Cloud, so type the deployment's
host name (the one in `nodered/flows.json`, *Cloud (MQTT over TLS)*). A
pasted `mqtts://` or `ssl://` prefix, `:port` or `/path` is stripped; the
port is always 8883.

NVS namespace `iot-smartbin`:

| Key | Value | Required |
|---|---|---|
| `wifi_ssid` | hotspot SSID | yes |
| `wifi_pass` | hotspot password (empty for an open network) | no |
| `mqtt_host` | broker host name | yes |
| `mqtt_user` | MQTT username | yes |
| `mqtt_pass` | MQTT password | no |

**While running**, the monitor takes one command per line, in any case:

- `HELP`: lists the commands.
- `STATUS`: team, MQTT client ID, the stored values (passwords masked),
  Wi-Fi and MQTT state, messages published ok/failed, reconnects, and the
  publish period.
- `PUB`: publish one telemetry message now (`"event":"manual"`), or
  `ERR not connected to the broker`.
- `PROVISION`: publish `offline` (retained), disconnect, ask for all five
  values, save them, reboot.
- `FORGET`: publish `offline`, disconnect, erase the namespace, reboot. The
  next boot then waits at the prompts.

Anything else answers `ERR unknown command. Type HELP`. Commands typed
while a classification runs wait until it ends (it blocks `loop()`).

The values are plain text in flash: this build has no flash or NVS
encryption, and the serial port takes commands from anyone with a cable
([`../docs/security.md`](../docs/security.md#the-firmware-as-built-today)).
The program's own tip, "type FORGET at startup to erase them (do this
before you return the kit)", leaves the bin at the prompts; power it off
there.

## Options

Every option is a `#define` in [`include/config.h`](include/config.h),
with its default and why. Override any of them in `platformio.ini`, e.g.

```ini
[env:camera]
build_flags = -DSMARTBIN_FRAME_WIDTH=640 -DSMARTBIN_STREAM_MAX_CLIENTS=3
```

The main ones: frame width (320, 640, 800, 1600) and JPEG quality, frame
buffer size, stream viewer cap (1) and send timeout (5 s), the WiFi
settings above, pins and bus clocks (the ultrasonic sensor and LED
included), `SMARTBIN_DETECT_DISTANCE_CM` (15 cm), `SMARTBIN_SE_ENABLE` /
`SMARTBIN_SE_I2C_ADDR`, `SMARTBIN_CLASSIFIER_ENABLE` (1 by default; with
0, also drop ESP_TF from `lib_deps`, as `camera-noml` does),
`SMARTBIN_CLASSIFIER_HEAP_RESERVE` (20 KiB with HTTP off, 16 KiB per
viewer plus 16 KiB with it on; see *Classifier* → *Memory*),
`SMARTBIN_HTTP_ENABLE` (0 by default) and `SMARTBIN_MQTT_TLS_VERIFY` (0 by
default; see *Cloud (MQTT over TLS)*). Bad values fail the build with a message naming the
option: hostname, SSID and password lengths, an unknown width, a quality
outside 0–63, a buffer size that is not a multiple of 4, viewers outside
1–8, an SE address outside 0x08–0x77, and an I2C clock above 100 kHz with
the SE built in (each checked to fire on 2026-11-07).

Not in `config.h`: the team ID (`TEAM_ID`, `"T20"`), the MQTT port (8883),
keepalive (15 s) and publish period (`PERIOD_MS`, 300,000 ms), and the
state machine's intervals are constants in `src/main.cpp`.

## Pins

Classic ESP32 DevKitC:

| Signal | GPIO | Notes |
|---|---|---|
| SPI SCLK / MISO / MOSI | 18 / 19 / 23 | Arduino's `SPI` (VSPI), 8 MHz |
| Camera CS | 5 | |
| I2C SDA / SCL | 21 / 22 | camera SCCB, and the ATECC608A when fitted; 100 kHz |
| Ultrasonic trigger / echo | 26 / 27 | `SMARTBIN_PIN_US_TRIG`, `SMARTBIN_PIN_US_ECHO` (*Item detection*) |
| LED | 25 | `SMARTBIN_PIN_LED`, high = on |

The camera wiring is confirmed at 3.3 V (owner, 2026-11-04). The
ultrasonic sensor came later: its model, supply voltage, and whether its
echo needs a divider for the 3.3 V input are not known (QUESTIONS Q13).
ESP32 GPIOs are not 5 V tolerant. The core always enables the internal
I2C pull-ups; they are weak, so external 4.7 kΩ pull-ups are better.
GPIO 34–39 are input only and GPIO 6–11 belong to the flash. The lab kit's
`include/iot_pins.h` is not this map and puts other parts on GPIO 5, 25,
26 and 27 (*Lab-kit headers*).

## Lab-kit headers

`include/iot_common.h`, `iot_display.h`, `iot_pins.h` and
`iot_provision.h` are given code from the IoT@UCI course kit (Fall 2026,
ESP32 DevKit V1), added with the MQTT code in 337fb95. They carry no
licence notice ([`third_party/THIRD_PARTY.md`](third_party/THIRD_PARTY.md)).
What the firmware uses of them:

- `iot_provision.h`, all of it: `iotReadLine()` (the 3 s boot window and
  the prompts), `iotAsk()`, `iotMasked()` (a password shown as its length)
  and `iotCleanHost()` (strips `mqtts://`, `ssl://`, a port, a path). Its
  comment still says "HiveMQ console".
- `iot_common.h`: included by `main.cpp`, but none of its functions is
  called; `setup()` starts Serial, SPI and Wire itself, on `config.h`'s
  pins. It includes `iot_pins.h`.
- `iot_pins.h`: only through `iot_common.h`; none of its values is used.
- `iot_display.h`: included nowhere (it needs Adafruit_SSD1306, which is
  not in `lib_deps`).

`iot_pins.h` is the kit's reference pin map for its own parts (LEDs,
buzzer, buttons, potentiometer, servo, OLED, LoRa), not this firmware's;
the firmware's pins are in `config.h` (*Pins*). Wiring a kit part where
`iot_pins.h` puts it would collide with the bin on four GPIOs:

| GPIO | Bin (`config.h`) | Kit (`iot_pins.h`) |
|---|---|---|
| 5 | camera CS (`SMARTBIN_PIN_CAM_CS`) | `OLED_CS` |
| 25 | LED (`SMARTBIN_PIN_LED`) | `LORA_DIO0` |
| 26 | ultrasonic trigger (`SMARTBIN_PIN_US_TRIG`) | `LORA_RST` |
| 27 | ultrasonic echo (`SMARTBIN_PIN_US_ECHO`) | `BUZZER` |

Both maps put SPI on 18/19/23 and I2C on 21/22, so kit parts there share
the camera's buses. The kit's I2C parts (BMP280 0x76, MPU6050 0x68,
ATECC608A 0x60 in `iot_pins.h`) do not clash with the OV2640 at 0x30; an
SPI part needs a CS of its own and a camera that releases MISO
([`../docs/hardware-camera.md`](../docs/hardware-camera.md)).

## How it works

`setup()` in `src/main.cpp` runs: Serial, the LED and the ultrasonic
sensor, SPI and Wire, the SE probe (`camera-se` only), the frame buffers
and the capture task, the Serial provisioning window (which waits for
input when nothing is stored), the MQTT client, WiFi, mDNS, HTTP (only with
`SMARTBIN_HTTP_ENABLE=1`), and last the classifier. `loop()` then runs, on
each pass: the bin's state machine (*Item detection*), the Serial console,
the WiFi keep-alive, the MQTT connection and its heartbeat, and, with HTTP
on, the HTTP server.

- **Item detection** (`src/ultrasonic.cpp`, `src/led.cpp`,
  `updateSmartBin()` in `src/main.cpp`): see *Item detection* below.
- **Provisioning** (`src/main.cpp`, `include/iot_provision.h`): see
  *Provisioning over Serial*.
- **Capture** (`src/frames.cpp`): one task is the only caller of the camera
  (`src/arducam.cpp`, or `src/testpattern.cpp` in that env). Init is retried
  every 5 s; 5 failed captures in a row put the camera in the error state
  and re-initialise it, except for frames that do not fit the buffer
  (`camera: FRAME TOO BIG`). Two buffers of `SMARTBIN_FRAME_BUF_SIZE` (at
  320x240, 12 KiB with HTTP off and 16 KiB with it on) are allocated before
  WiFi starts. A viewer holds a reference while it sends a frame and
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

## Item detection (ultrasonic sensor and LED)

The collaborator's code (fec3c49, PLAN D13): an ultrasonic distance sensor
looks for an item; when one is there, the bin turns the LED on, classifies
the next camera frame, turns the LED off, and waits for the item to go.
`loop()` calls `updateSmartBin()` on every pass. Nothing of it has been
seen working on the board.

- **Sensor** (`src/ultrasonic.cpp`): trigger on GPIO 26, echo on GPIO 27.
  One reading is a 10 µs trigger pulse, then `pulseIn()` on the echo with
  a 30 ms timeout; the distance is echo µs × 0.0343 / 2, in cm. No echo
  within 30 ms (about 5 m, or no sensor) reads as -1. A reading can block
  `loop()` for those 30 ms.
- **LED** (`src/led.cpp`): GPIO 25, driven high for on, off at boot. What
  the LED is for (an indicator, or light for the camera) and how it is
  driven are not recorded (QUESTIONS Q13).
- **In range**: a reading above 0 and at most `SMARTBIN_DETECT_DISTANCE_CM`
  (15 cm).

The state machine starts in the first state:

1. **`WAITING_FOR_ITEM`**: a reading every 100 ms (`kSensorIntervalMs`).
   Each reading in range counts; any other resets the count. At 2 in a row
   (`kRequiredDetections`), so at least 100 ms after the item arrives: LED
   on, publish `item_detected`, go to 2.
2. **`PROCESSING_ITEM`**: 300 ms (`kLedSettleMs`) after entering, with the
   LED on, run one classification (*Classifier*), which blocks `loop()`
   for its whole run. Then LED off, publish `classification_complete` with
   the result or the reason it failed, go to 3. There is no reading in this
   state.
3. **`WAITING_FOR_REMOVAL`**: a reading every 300 ms
   (`kRemovalIntervalMs`). The first reading out of range or -1 counts as
   removal (one reading, unlike the two for detection, so a single missed
   echo ends it too): the result is cleared, publish `item_removed`, go
   to 1.

After the classification the bin does nothing else with the result: no
actuator, no sorting (QUESTIONS Q16). The state machine runs whether or not
MQTT is connected or the camera works: events while disconnected are
dropped, and without a camera the classification fails with `CAMERA_ERROR`
or `NO_FRAME` and the cycle goes on. The messages and their fields are in
[`../docs/API.md`](../docs/API.md#mqtt).

Serial log for one item:

```text
ultrasonic: 8.53 cm (1/2)
ultrasonic: 8.47 cm (2/2)
bin: item detected!
MQTT event published: item_detected
camera: classifying item...
classify: trash 0.8828 (q 98) frame <seq> 320x240 <bytes> bytes; decode ...
===== MEMORY: AFTER CLASSIFIER =====      (then three heap lines)
RESULT: trash (probability: 0.8828)
bin: processing complete; waiting for removal
MQTT event published: classification_complete
bin: item removed; ready
MQTT event published: item_removed
```

A failed classification prints one of `classifier: NOT READY - initialization
failed`, `classifier: CAMERA ERROR`, `classifier: NO FRESH FRAME`,
`classifier: PROCESSING FAILED` or, without the classifier, `classifier:
disabled` instead of the `RESULT` line. With MQTT down, each `MQTT event
published` line is `MQTT: cannot publish event <name>; disconnected`
instead. Each `MQTT event published` line follows a `PUB iot/T20/telemetry
{...}` line with the message.

## Classifier

The classifier runs the trash/recyclable model from
[`../tinyML/`](../tinyML/README.md) on the bin: once for each item the
ultrasonic sensor detects (*Item detection*; the result goes out over
MQTT) and, in a build with `SMARTBIN_HTTP_ENABLE=1`, for each
`POST /api/classify` (contract in [`../docs/API.md`](../docs/API.md)). It
is built in when `SMARTBIN_CLASSIFIER_ENABLE` is 1, the default, which is
every env except `camera-noml`. One classification, in `loop()`:

1. Wait for the first frame captured **after** the classification starts, at most
   `SMARTBIN_CAPTURE_TIMEOUT_MS` + 0.5 s. If none arrives, the result is
   "no frame" (HTTP `503 no frame yet`, MQTT `NO_FRAME`), or "camera
   error" while the camera is in its error state (HTTP `503 camera error`,
   MQTT `CAMERA_ERROR`).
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

While a classification runs, `loop()` does nothing else: no ultrasonic
readings, no Serial commands, no MQTT traffic, and with HTTP on it accepts
no connections, so `/`, `/capture` and `/api/status` wait (API.md says
so). Open streams keep going.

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
| Static RAM | +3,660 | 3,100 of it the JPEG decoder's work area inside esp32-camera |

TFLM's `arena_used_bytes` was 103,520 on the host. The board reports its own
value in the boot log and in `/api/status`.

How the memory is allocated, and why:

- **Once, at the end of `setup()`**, after WiFi, MQTT's buffers, mDNS and
  HTTP have taken theirs, so what remains is known. Taking it earlier, or as a static
  array, would take it from WiFi instead, which fails harder, and a static
  array can never be given back.
- **In separate blocks** (73,728, 30,720 and 11,400 bytes) instead of one
  of 104 KB or more. The classic ESP32's heap is split into regions, and its
  largest free block is often under 100 KB (estimate).
- **Only if enough stays free afterwards**:
  `SMARTBIN_CLASSIFIER_HEAP_RESERVE`, for what still allocates once
  `setup()` is done. With HTTP off (the default) it is 20 KiB: about 12 KB
  for the MQTT connection at the TLS handshake (the server's flight in WiFi
  RX buffers under lwIP's 5,760-byte window, WiFiClient's 1,436-byte buffer,
  two send segments of a whole MSS each, the socket), about 4 KB for other
  traffic and short allocations, and 4 KB for fragmentation. With HTTP on
  it is (1 + `SMARTBIN_STREAM_MAX_CLIENTS`) × 16 KiB, 32 KiB with the
  default one viewer: each viewer's 4 KiB task and its TCP and WiFi
  buffers, plus as much again for the rest. Both are estimates from the
  core's sdkconfig and the library sources (`include/config.h` has the
  breakdown); the board's `lowest so far` after the first MQTT connect
  shows how much was really used.
- Otherwise it frees everything, logs why with the heap figures, and
  reports `"ready": false, "error": "ESP_ERR_NO_MEM"`. Each detected item
  then gets `classify_error` `NOT_READY` with `classify_error_detail`
  `ESP_ERR_NO_MEM` over MQTT, `/api/classify` (HTTP on) answers
  `503 classifier error`, and the rest of the bin works as before.
- A classification allocates nothing.

**It is tight.** The first boot on the owner's board (2026-11-11, with
2 × 32 KiB frame buffers and two viewers) had 119,736 bytes free after HTTP
start, largest block 110,580, and the classifier failed with
`ESP_ERR_NO_MEM`: it needs 115,848 bytes plus the reserve. So the defaults
changed: frame buffers 2 × 16 KiB and one viewer (master b38ade6). Then
BearSSL's static TLS memory (16,728 bytes more static RAM on this branch)
ate most of what that gained, so with HTTP off the buffers are now
2 × 12 KiB, the reserve 20 KiB, and the join no longer starts a soft AP.
The budget for these defaults, the lines that confirm it and what to try
if it still fails are under *Cloud (MQTT over TLS)* → *First hardware
run*: about 26 KB should stay free after the classifier against the
20 KiB reserve (arithmetic, not measured).

With HTTP on, the same arithmetic leaves about 17 KB after the classifier
(16 KiB buffers, and 1,560 bytes more static RAM for the HTTP code) against
a 32 KiB reserve for one viewer, so the classifier will most likely report
`ESP_ERR_NO_MEM` there; the stream and the classifier together need the
levers listed there, or PSRAM (estimate).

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

At boot, after the HTTP line (`HTTP server disabled: TinyML-only mode
(SMARTBIN_HTTP_ENABLE=0)` or, with HTTP on, `http: port 80, ...`) and the
diagnostic blocks below, one of:

```text
classifier: ready in <ms> ms: model 306952 bytes (440f054fdbac..., from tinyML/output/epochs25/trash_classifier.tflite), input 96x96x3 int8 (scale 1, zero point -128), arena 104448 bytes, <n> used; heap free <n>, largest block <n>, lowest so far <n>
classifier: not ready: ESP_ERR_NO_MEM: free heap would be below the 20480-byte runtime reserve (SMARTBIN_CLASSIFIER_HEAP_RESERVE); heap free <n>, largest block <n>, lowest so far <n>
classifier: not built in (SMARTBIN_CLASSIFIER_ENABLE=0)
```

Debug output, marked "for debugging memory only" in the code: the
classifier prints `===== CLASSIFIER STARTUP DIAGNOSTICS =====` and
`=== HEAP AFTER ALL CLASSIFIER ALLOCATIONS ===` blocks at boot (*First
hardware run*), and `main.cpp` prints a `===== MEMORY: PERIODIC CHECK =====`
block every 30 s and a `MEMORY: AFTER CLASSIFIER` one after each
classification.

Per classification, one of:

```text
classify: trash 0.8828 (q 98) frame <seq> 320x240 <bytes> bytes; decode <ms> ms, invoke <ms> ms, total <ms> ms; loop stack <n> bytes never used; heap free <n>, largest block <n>, lowest so far <n>
classify: frame <seq> (<bytes> bytes): JPEG decode failed (<reason>)
```

### Not measured

- **The classifier has not run on the board yet**: on the one boot so far
  (2026-11-11) it reported `ESP_ERR_NO_MEM` (*Memory*). Not measured:
  whether the memory fits with today's defaults, the decode and invoke
  times, the loop stack, the persistent arena on a 32-bit build, and the
  answers on real frames. ESP_TF's README times only the ESP32-S3, whose
  vector kernels the classic ESP32 lacks.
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
(*Provisioning over Serial*) and kept in NVS. The MQTT code is the
collaborator's (337fb95, PLAN D14), from the course's Lab 5 template; the
TLS under it is this branch's. Topics, Last Will, publish timing and the
payload: [`../docs/API.md`](../docs/API.md#mqtt).

**Broker and logins.** The broker is an EMQX Cloud deployment, TLS on port
8883; `nodered/flows.json` names its host,
`pea88981.ala.us-east-1.emqxsl.com`. Who owns the deployment is not
recorded (QUESTIONS Q14). There are up to three logins, each entered in a
different place, and none of them is in the repository:

- **The bin**: an MQTT username and password, typed with `PROVISION` and
  kept in the board's NVS.
- **Node-RED**: an MQTT username and password in the flow's `EMQX Cloud`
  broker node (Security tab). An exported flow carries no credentials, so
  each Node-RED install needs them entered once (*Dashboard* below).
- **E-mail alert** (optional): an SMTP login in the flow's `e-mail` nodes
  (Gmail, port 465, in the export). The flow's own note asks for an app
  password, never a university password.

MQTT users are issued in the EMQX Cloud console by its owner (the code's
comment points at its Access Management tab). Nothing says whether the bin
and Node-RED share one user. The provisioning prompt and
`include/iot_provision.h` still say "HiveMQ": that is left from the lab
template, not the broker in use.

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

**Telemetry**: one JSON object on `iot/T20/telemetry` per bin event, every
5 minutes, and on Serial `PUB`; retained `online`/`offline` on
`iot/T20/status`, with `offline` as the Last Will. The topics, timing and
every field (`event`, `classify_error` and `classify_error_detail`
included) are specified once, in
[`../docs/API.md`](../docs/API.md#mqtt). Since 2026-11-13 each message ends
with `event`, and a failed classification adds why.

**Dashboard** (`nodered/flows.json`, Dashboard 2). To run it:

1. Install Node-RED and, under *Menu → Manage palette → Install*, the two
   add-ons the flow was exported with: `@flowfuse/node-red-dashboard`
   1.36.1 (Dashboard 2) and `node-red-node-email` (5.2.5 in the export;
   only the optional e-mail alert uses it).
2. *Menu → Import*, select `firmware/nodered/flows.json`, and import it.
3. Open the `EMQX Cloud` broker node (double-click an MQTT-in node, then
   the pencil next to the broker) and enter the MQTT username and password
   on its Security tab. The host, port 8883 and TLS are already set; its
   TLS setting "Verify broker (system CAs)" checks the broker's
   certificate, unlike the bin's default. For the e-mail alert, enter the
   SMTP login in the tab's `e-mail` node too (its recipient is set in the
   export), or leave it out.
4. Deploy, and open `http://localhost:1880/dashboard/147smartbin` (1880 is
   Node-RED's default port).

The page shows, from the tab "147 Smart Bin cloud dashboard": Device status
(`online`/`offline` from the status topic), Item Detection (YES/NO), LED
status (ON/OFF), an Item Distance gauge (0–50 cm) and a Distance text, a
WiFi Signal gauge (-100 to -30 dBm), and **the prediction**: the
Classification text, the Trash Probability gauge (%) and the Trash
Probability History chart (one point per prediction, kept for an hour).
The three prediction widgets update only on a prediction
(`classification_complete` with a class), so they keep the last one across
heartbeats and removals; the text gives its time, or `no prediction
(NOT_READY: ESP_ERR_NO_MEM)` and the like when it failed. Messages without
`event` (older firmware) never update them. The Distance gauge ignores -1,
and the Distance text then says `no reading (nothing in range)`. When the
status changes from `online` to `offline`, an alert stays on the page until
dismissed, and a note follows when the bin is back online; both also go to
the e-mail node.

To check the widgets without the board, click the three inject nodes on
that tab, which feed the processing function directly: **Test: fake
prediction** (trash, 88.28 %), **Test: failed classification**
(`NOT_READY`, `ESP_ERR_NO_MEM`) and **Test: item removed** (the prediction
must stay). Then put a real item in front of the board and watch for a new
point on the chart.

The export has two more tabs. "Lab 5 cloud dashboard" (page
`/dashboard/Lab5`) is the course template: it subscribes to the same
telemetry but looks for `temp_c` and `press_hpa`, which the bin does not
send, and its offline detector has its own `e-mail` node, so with both tabs
deployed and SMTP set up, one offline event sends two e-mails. "Flow 1"
holds only Node-RED's Docker volume note. Both can be disabled.

**First hardware run.** Build and flash `camera` (`pio run -d firmware -t
upload`, then `pio device monitor -b 115200`), provision it if it asks
(*Provisioning over Serial*), and look for, in this order:

```text
frames: 2 buffers of 12288 bytes in internal RAM
Type PROVISION or FORGET within 3 seconds...
MQTT credentials loaded from NVS.          (or the prompts, on the first boot)
MQTT: *** TLS does NOT verify the broker (SMARTBIN_MQTT_TLS_VERIFY=0) ***
MQTT: TLS by BearSSL, 15176 bytes of static RAM (input buffer 8005, output 597)
MQTT client ID: smartbin-<8 hex digits>
heap after WiFi start: <free> bytes free, largest block <n>, lowest so far <n> (internal RAM)
heap after HTTP disabled: <free> bytes free, largest block <n>, lowest so far <n> (internal RAM)
Largest free block: <n> bytes     (in CLASSIFIER STARTUP DIAGNOSTICS)
=== HEAP AFTER ALL CLASSIFIER ALLOCATIONS ===   (then Free / Largest / Reserve required)
Reserve required: 20480 (SMARTBIN_CLASSIFIER_HEAP_RESERVE, MQTT and WiFi)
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
- **The classifier's budget** (`camera`, HTTP off; arithmetic from the
  2026-11-11 boot, not measured). That boot had 119,736 bytes free after
  HTTP start with 2 × 32 KiB frame buffers, STA only, no MQTT and 51,084
  bytes of static RAM:

  | Step | Bytes |
  |---|---|
  | Free after HTTP start, 2026-11-11 | 119,736 |
  | Frame buffers 2 × 32 KiB → 2 × 12 KiB | +40,960 |
  | Static RAM 51,084 → 68,964 (MQTT, BearSSL) | −17,880 |
  | PubSubClient's buffer | −512 |
  | **Free before the classifier** (`heap after HTTP disabled`) | **≈ 142,300** |
  | The classifier's three blocks | −115,848 |
  | **Free after it** (`Free:` under `HEAP AFTER ALL CLASSIFIER ALLOCATIONS`) | **≈ 26,450** |
  | Reserve with HTTP off | 20,480 |
  | **Margin** | **≈ 6,000** |

  Smaller items (the credential Strings, heap block headers, the HTTP
  listen socket no longer opened) are a few hundred bytes either way
  (estimate). The soft AP that the AP+STA join used to start would have
  come out of this margin too; its cost was never measured (a few KB,
  estimate), and the 2026-11-11 boot ran STA only.
- **The largest block**: the 73,728-byte temporary arena needs one block.
  The heap region after static RAM runs from 0x3FFBDB5C + static RAM (the
  core's linker script reserves Bluetooth's memory below it) to 0x3FFE0000,
  so with 68,964 bytes static it is about 71 KB in all, too small. The
  arena has to come from the region at the top of DRAM (about 111 KB),
  where 2026-11-11's largest block of 110,580 must have been. The board's
  `Largest free block` must be at least 73,728 (estimate from the linker
  script and ESP-IDF's memory layout).
- **After MQTT connects**: `lowest so far` in `heap after MQTT connect`,
  subtracted from the classifier's `Free:`, is what the handshake really
  took out of the 20 KiB reserve.
- **If it still says `not ready: ESP_ERR_NO_MEM`**, in this order:
  1. Trim the persistent arena (30,720 bytes, sized on a 64-bit host).
     Build once with `-DSMARTBIN_CLASSIFIER_HEAP_RESERVE=4096`, so the
     classifier starts and prints `arena 104448 bytes, <used> used`. Then
     set `kPersistentArenaBytes` in `src/classifier.cpp` to <used> − 73,728
     plus about 1 KiB, and drop the override.
  2. Smaller frame buffers: `-DSMARTBIN_FRAME_BUF_SIZE=10240` gives 4 KiB
     more. The largest saved frame is 8.0 KB, so watch for `camera: FRAME
     TOO BIG`.
  3. mDNS off: with HTTP off nothing connects to the bin, and `MDNS.begin`
     takes a 4 KiB task plus its records and sockets, about 5 KB
     (estimate). This is a code change in `setup()`, not made yet.
  4. `camera-noml`, which leaves out the classifier.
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

Partition table: the core's **`min_spiffs.csv`**: a 20 KB `nvs` partition
at 0x9000 (where `PROVISION` keeps the credentials), two OTA app slots of
1,966,080 bytes (1.875 MB) each, a 128 KB SPIFFS we do not use, and a 64 KB
core dump partition (the core's build writes core dumps to flash).
`pio run -d firmware -t erase` erases the whole flash, the credentials
included.

Why this one: the firmware uses no filesystem (the page is embedded), so
the 1.375 MB SPIFFS of the core's `default.csv` would be dead space, while
its 1,310,720-byte slots would already be 92 % full with the camera build
(1,205,921 bytes, the classifier's model included). `min_spiffs.csv` leaves
39 % of each slot free for later work such as TLS. Both tables keep two OTA slots, so adding OTA later needs
no re-partitioning. There is no OTA code yet; a serial flash writes the
app to `app0`.

## RAM

Measured: 68,964 bytes of static data (`camera`; 65,304 in `camera-noml`),
15,176 of them the `BearSSLClient` object (MQTT's TLS, *Cloud (MQTT over
TLS)*). Everything else here is an estimate until the board runs. The boot log prints the internal heap
(free, largest free block, lowest so far) at boot, after the frame buffers,
after WiFi start, after HTTP start (or "HTTP disabled"), and before and
after each MQTT connect; `/api/status` carries the same figures when HTTP
is on, and the capture task and each stream task log how much of their
stack was never used.

What takes the heap: the core's 8 KiB `loop()` task (before `setup()`),
then the two frame buffers (2 × 12 KiB by default, 2 × 16 KiB with HTTP
on), a 4 KiB capture task,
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
- **`secrets.h`** (only the AP password still matters, *WiFi*): in cmd,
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

- This branch on the board: boot, and the heap and stack figures the log
  prints. (An earlier build booted on 2026-11-11.)
- The ultrasonic sensor and the LED: readings, the 15 cm threshold, the
  two-reading detection and one-reading removal, and the echo's voltage
  (QUESTIONS Q13).
- Provisioning over Serial: the 3 s window, the prompts, NVS storage,
  `FORGET` and `PROVISION` while running.
- WiFi: STA join, AP fallback, the 10 s reconnect, on real networks; that
  the AP+STA join really started an open soft AP and that STA mode does
  not, and the heap that saves.
- The classifier's budget with HTTP off (about 26 KB free after it, the
  20 KiB reserve and how much of it the TLS handshake uses) and the largest
  free block; see *First hardware run*.
- 12 KiB frame buffers against real scenes (`camera: FRAME TOO BIG`).
- mDNS on real networks and phones.
- Camera capture: the OV2640 answered on 2026-11-11; whether frames came
  and looked right is not recorded, and the SPI clock, frame sizes and rate
  are not measured.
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
  -100..-30 dBm gauge is unchecked, and so are the run steps under
  *Dashboard* (written from the flow file, 2026-11-14).
- `pio run -t upload` and `pio device monitor` themselves.
- Anything on Windows (build, upload, monitor, host tests), and the host
  tests on macOS.
