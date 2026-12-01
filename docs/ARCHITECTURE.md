# 147-smart-bin: system architecture

The smart bin is a classic ESP32 with a camera, an ultrasonic sensor, a
servo-driven lid and an ATECC608A secure element. When an item lands on the
lid, the bin takes one camera frame, classifies it as **trash** or
**recyclable** with a small neural network that runs on the ESP32 itself,
turns the lid towards the matching side, and reports what happened over
MQTT (TLS) to an EMQX Cloud broker. Every telemetry message is signed by the
secure element. A Node-RED dashboard and a CSV logger on a laptop subscribe
to the broker today. A database server (Caddy, Node-RED and PostgreSQL on a
small VPS) is built and waiting for the team to connect EMQX to it.

This file explains how the pieces fit together, from the wires on the bin
to the database, and has a dedicated [Security](#10-security) section. It
links to the other docs for depth instead of repeating them.

**Status as of 2026-12-01, master `95df687`** (equal to `origin/master`).

| Part | State | Evidence |
|---|---|---|
| Firmware on the bin | ran two reliability runs, 2026-11-20 to 2026-11-26 | measured on hardware (CSV logs in `firmware/src/mqtt_logs/`) |
| On-board classifier | ready on every one of 67 detected items; 65 gave a label, 2 failed (no frame, camera error) | measured on hardware (same logs); accuracy on real items not measured |
| ATECC608A signing | 1,553 of 1,553 telemetry messages signed and verified | measured (logs; verified on the server 2026-11-30, `docs/DEPLOY.md` step 8) |
| MQTT over TLS, broker verified | the runs connected with the default build, which verifies the broker | inferred from the code defaults and the logs; the exact build flags of the runs are not recorded |
| Servo lid | in the code since 2026-11-20 | no hardware result recorded |
| Node-RED dashboard (laptop) | flow in the repo | not recorded whether it ran during the tests |
| CSV logger (laptop) | wrote both runs | measured (the CSV files) |
| Database server (VPS) | built and tested 2026-11-30; holds the two runs, imported from CSV | from `docs/DEPLOY.md` and `docs/INTEGRATION.md`, not re-checked for this file |
| EMQX → server link and ingest flows | **pending, the team's job** | `docs/INTEGRATION.md` sections 3 and 4 |
| HTTP viewer and stream on the bin | in the code, off by default | built 2026-11-13; no use with the current defaults recorded |

The firmware on master is the code of commit `06212db` (2026-11-20, the
start of the reliability runs) plus one change: the servo's centre angle
went from 110° to 95° in `95df687`. Whether `95df687` itself builds is not
recorded; see [Build envs](#build-envs-and-their-state).

**How evidence is marked below.** *measured* = seen on the real hardware,
with date and source; *host* = measured on a PC build of the same code;
*code* = read from the code on master, not run; *docs* = taken from another
doc and not checked in the code; *estimate*; *untested*. Where the code and
an older doc disagree, this file follows the code on master and lists the
gap in [section 11](#11-known-issues-open-questions-and-next-steps).

### Where to find more

| Topic | File |
|---|---|
| Decisions D1–D16, history and status | [`PLAN.md`](PLAN.md) |
| MQTT topics and payload, HTTP API (contract) | [`API.md`](API.md) |
| Open questions for the owner | [`QUESTIONS.md`](QUESTIONS.md) |
| Firmware: build, provisioning, classifier memory, TLS details | [`../firmware/README.md`](../firmware/README.md) |
| Camera wiring, power, frame sizes | [`hardware-camera.md`](hardware-camera.md) |
| Secure element protocol, threat models, phone↔bin options | [`security.md`](security.md) |
| Database server plan, decisions and risks | [`DEPLOY.md`](DEPLOY.md) |
| Server how-to for the team (access, ingest flows, EMQX setup) | [`INTEGRATION.md`](INTEGRATION.md) |
| Database tables and views | [`../firmware/db/schema.sql`](../firmware/db/schema.sql) |
| Model training | [`../tinyML/README.md`](../tinyML/README.md) |
| PC mock of the bin's HTTP API | [`../tools/README.md`](../tools/README.md) |

Several of these predate the servo, the signing and the TLS change of
2026-11-20, so parts of them are out of date. Section 11 lists where.

---

## 1. System overview

```
 THE BIN                                       CLOUD                        LAPTOPS
 ┌────────────────────────────────────────┐
 │ ESP32 DevKitC (classic, no PSRAM)      │
 │  GPIO 14/12 ── ultrasonic sensor       │
 │  GPIO 25 ──── LED                      │
 │  GPIO 26 ──── servo (lid)              │
 │  SPI ──────── Arducam Mini 2MP Plus    │
 │  I2C ──────── OV2640 SCCB (0x30)       │
 │         └──── ATECC608A (0x60): signs  │
 │  TinyML classifier (on the ESP32)      │
 └──────────────────┬─────────────────────┘
                    │ Wi-Fi (a hotspot, STA mode)
                    │ MQTT over TLS (≤ 1.2), port 8883
                    │ BearSSL, broker certificate verified
                    ▼
          ┌─────────────────────────┐   MQTT/TLS 8883   ┌────────────────────────────┐
          │ EMQX Cloud Serverless   │ ────────────────▶ │ Node-RED Dashboard 2  LIVE │
          │ (AWS us-east-1)         │ ────────────────▶ │ mqtt_logger.py → CSV  LIVE │
          └───────────┬─────────────┘                   └────────────────────────────┘
                      │ HTTP integration: one rule per topic       PENDING (team)
                      │ HTTPS POST + X-Smartbin-Secret header
                      ▼
  VPS 147smartbinuci.duckdns.org (Vultr, Debian 13)                BUILT 2026-11-30
  ┌───────────────────────────────────────────────────────────┐
  │ Caddy :443 (:80 redirects): checks the secret, strips it  │
  │   └▶ Node-RED 5.0.9, 127.0.0.1:1880, /ingest/<kind>        │   ingest flows PENDING (team)
  │        └▶ PostgreSQL 17, 127.0.0.1:5432, database smartbin │   holds the CSV imports only
  └───────────────────────────────────────────────────────────┘
```

Three things to keep in mind:

- **The bin is the only producer.** Everything downstream subscribes to, or
  copies, what it publishes on `iot/T20/...`.
- **The broker is the hub.** The bin never talks to the laptops or the VPS
  directly. If EMQX is down, nothing moves; the bin queues nothing and
  drops events while disconnected.
- **Two independent consumers.** The laptop path (dashboard, CSV logger)
  works today. The server path needs the EMQX connector and four Node-RED
  flows that the team still has to build.

The phone viewer from the original MVP (MJPEG stream on the bin's own HTTP
server) is still in the code but switched off by default
(`SMARTBIN_HTTP_ENABLE=0`, PLAN D12, QUESTIONS Q17): without PSRAM there is
not enough heap for it next to the classifier and TLS.

---

## 2. Hardware

### Parts

| Part | What it does | Interface | Evidence |
|---|---|---|---|
| ESP32 DevKitC, classic ESP32, 4 MB flash, **no PSRAM** | runs everything | USB serial for flashing, logs and provisioning | owner's answer Q1/D9 (2026-11-04) |
| Arducam Mini 2MP Plus (OV2640 behind Arducam's FIFO chip) | one JPEG frame per classification, 320x240 | SPI (VSPI, 8 MHz) for the FIFO, I2C/SCCB at 0x30 for the sensor | owner's answer Q2; found on the board 2026-11-11; frames classified in the 2026-11 runs (measured) |
| Ultrasonic distance sensor | notices an item within 12 cm | trigger + echo GPIO | readings in the run logs (measured); **model and supply voltage unknown** (Q13) |
| Servo | turns the lid left (trash) or right (recyclable), then back to centre | 50 Hz PWM, 500–2,400 µs pulses | code (5d7b32e, 2026-11-20); no hardware result recorded; model and power supply not documented |
| LED | on while an item is being classified | GPIO, high = on | code; purpose (indicator or light for the camera) and driver not recorded (Q13) |
| ATECC608A secure element | holds a P-256 private key in slot 0 and signs telemetry | I2C at 0x60 | signatures in the run logs (measured). A lab-kit part: the kit's `iot_pins.h` calls it a Qwiic breakout, and the lab code says to ask a TA if it is not provisioned. Its config and data zones read as locked (inferred: the firmware signs only then, and it signed) |

### Pin map (from `firmware/include/config.h` on master)

| Signal | GPIO | Macro | Notes |
|---|---|---|---|
| SPI SCLK / MISO / MOSI | 18 / 19 / 23 | `SMARTBIN_PIN_SPI_*` | camera FIFO; 8 MHz (`SMARTBIN_SPI_CLOCK_HZ`) |
| Camera CS | 5 | `SMARTBIN_PIN_CAM_CS` | GPIO 5 is a strapping pin (`hardware-camera.md`) |
| I2C SDA / SCL | 21 / 22 | `SMARTBIN_PIN_I2C_*` | 100 kHz; OV2640 at 0x30, ATECC608A at 0x60. External 4.7 kΩ pull-ups recommended |
| Ultrasonic trigger | **14** | `SMARTBIN_PIN_US_TRIG` | moved from 26 on 2026-11-20 |
| Ultrasonic echo | **12** | `SMARTBIN_PIN_US_ECHO` | moved from 27 on 2026-11-20. **GPIO 12 is a strapping pin**, see below |
| LED | 25 | `SMARTBIN_PIN_LED` | |
| Servo signal | **26** | `SMARTBIN_PIN_SERVO` | added 2026-11-20 |

Servo angles: centre 95°, left (trash) 50°, right (recyclable) 140°, held
for 1,000 ms (`SMARTBIN_SERVO_*`; the centre was 110° until `95df687`).
Detection distance: 12 cm (`SMARTBIN_DETECT_DISTANCE_CM`; it was 15 cm
until 2026-11-20).

**GPIO 12 (echo).** On the classic ESP32, GPIO 12 (MTDI) is sampled at
reset to choose the flash voltage. If something holds it high during
reset, the chip selects 1.8 V for the flash and a module with 3.3 V flash
fails to boot. A sensor whose echo line idles low is fine; one that idles
high, or a 5 V echo with no divider, is not. (From Espressif's ESP32
documentation, not checked on this board. The runs booted, so the wiring
used then was fine.) If you rewire, prefer a non-strapping input.

**The lab kit's pin map is not the bin's.** `include/iot_pins.h` is the
course kit's reference map. A kit part wired where that file puts it would
collide with the bin on GPIO 5 (kit OLED CS), 14 (kit LoRa CS), 25 (kit
LoRa DIO0) and 26 (kit LoRa reset). The kit's servo pin (13) is not used.
`firmware/README.md` *Lab-kit headers* has an older version of this table.

### Power

- Every signal must stay at 3.3 V: ESP32 GPIOs are not 5 V tolerant.
  Whether the ultrasonic sensor runs on 5 V, and whether its echo goes
  through a divider, is not recorded (Q13).
- The camera's current is not measured (100–200 mA while capturing is an
  estimate in `hardware-camera.md`); it adds to Wi-Fi peaks of a few
  hundred mA.
- How the servo is powered is not documented. The kit's header says its
  servo runs from the 5 V rail. A servo can draw several hundred mA when
  it starts or stalls (estimate); on the same USB supply as the ESP32 that
  can cause brown-out resets. The runs show no resets (uptime only grew),
  but they do not show whether the servo was connected.
- How the bin was powered during the runs is not recorded.

---

## 3. Firmware

PlatformIO, `platform = espressif32@6.9.0`: Arduino-ESP32 core 2.0.17 on
ESP-IDF 4.4.7, board `esp32dev`, C++17 (PLAN D10). Libraries from the
registry, in `firmware/platformio.ini`:

| Library | Version | Used for |
|---|---|---|
| `nickjgniklu/ESP_TF` | 2.1.1 | TensorFlow Lite Micro + ESP-NN kernels (classifier) |
| `knolleary/PubSubClient` | 2.8 | MQTT 3.1.1 client |
| `arduino-libraries/ArduinoBearSSL` | 1.8.0 | TLS under MQTT |
| `sparkfun/SparkFun ATECCX08a Arduino Library` | 1.3.1 | public key and signatures from the ATECC608A |
| `madhephaestus/ESP32Servo` | **not pinned** | servo PWM |

ArduinoBearSSL's own dependencies are pinned but never compiled
(`lib_ignore`).

### Modules

| File | Job |
|---|---|
| `src/main.cpp` | boot order, Serial provisioning, Wi-Fi and fallback AP, mDNS, MQTT over TLS, telemetry and signing, the item state machine, the servo, the Serial console |
| `src/frames.cpp` | a capture task (priority 2, 4 KiB stack) that is the only caller of the camera and fills two frame buffers in turn |
| `src/arducam.cpp` | camera driver: FIFO over SPI, OV2640 set-up over SCCB with Arducam's own register tables (`third_party/`) |
| `src/testpattern.cpp` | fake camera with ten embedded JPEGs (env `testpattern`) |
| `src/classifier.cpp`, `src/bilinear.cpp` | the model: JPEG decode, resize to 96x96, int8 quantisation, TFLM inference |
| `src/ultrasonic.cpp`, `src/led.cpp` | distance reading (10 µs trigger, `pulseIn` with a 30 ms timeout, -1 on no echo) and the LED |
| `src/se.cpp`, `src/se_proto.c` | in-house read-only ATECC608A probe: wake, Info, config-zone reads, through an allowlist |
| SparkFun ATECCX08a library (called from `main.cpp`) | reads the slot-0 public key and signs each telemetry digest |
| `src/http.cpp`, `src/status_json.cpp`, `www/index.html` | HTTP viewer and API, only with `SMARTBIN_HTTP_ENABLE=1` |
| `include/config.h` | every build option, each overridable with `-D` |
| `include/iot_*.h` | the course kit's helpers; `iot_provision.h` gives the Serial prompts |
| `include/mqtt_ca.h` | DigiCert Global Root G2 as a BearSSL trust anchor (generated by `src/generate_ca.py` from `src/DigiCert_Global_Root_G2.pem`) |
| `model/` | the embedded `.tflite`, `model_info.h` (size, SHA-256) and `update_model.py` |
| `src/mqtt_logger.py`, `src/analyze_logs.py` | laptop tools (section 7), not firmware |

### Boot sequence (`setup()`, code)

1. Serial at 115,200 baud, version and heap line, the kit's banner.
2. I2C on 21/22 (the kit's `iotInitI2C()`).
3. In-house SE probe at 0x60: Info and config zone; logs presence, lock
   state and a variant guess.
4. SPI (the kit's `iotInitSPI()`).
5. SparkFun SE set-up: wake, read the config zone, check that the config
   and data zones are locked, read the slot-0 public key. Signing is on if
   that worked.
6. LED off, ultrasonic pins, servo to centre.
7. Camera CS high, then `SPI.begin` and `Wire.begin` a second time (K3);
   the SE probe runs a second time and its checks decide the final signing
   state.
8. Two 12 KiB frame buffers and the capture task. Camera init is retried
   every 5 s if it fails.
9. Provisioning: 3 s to type `PROVISION` or `FORGET`, then the
   credentials load from NVS. **With none stored, the bin waits at the
   Serial prompts with no timeout** (Q18).
10. MQTT client: ID `smartbin-` plus the low 32 bits of the eFuse MAC, trust
    anchors, keepalive 15 s, 512-byte buffer.
11. Wi-Fi: join the stored hotspot in STA mode (15 s). If that fails, start
    the bin's own access point `smartbin-XXXX` and keep retrying the
    hotspot every 10 s.
12. mDNS (`smartbin.local`); HTTP only if built in.
13. Last, the classifier takes its memory, but only if 20 KiB of heap stay
    free afterwards; otherwise it reports `NOT_READY` / `ESP_ERR_NO_MEM`
    and the rest of the bin runs without it.

`loop()` then runs, on every pass: a heap printout every 30 s (debug), the
servo's return timer, the item state machine, the Serial console, the
Wi-Fi keep-alive (every 10 s), the MQTT connection (SNTP first, then
connect with back-off from 1 s doubling to 30 s plus up to 0.5 s jitter,
each attempt capped at 10 s), `mqtt.loop()`, and the heartbeat every 300 s.

### Item state machine (`updateSmartBin()` in `main.cpp`, code)

```
 ┌─▶ WAITING_FOR_ITEM       read the sensor every 100 ms
 │      │ 2 readings in a row within (0, 12 cm]
 │      │ → LED on, publish "item_detected"
 │      ▼
 │   PROCESSING_ITEM        no readings; after 300 ms, classify the next
 │      │                   fresh frame (this blocks loop())
 │      │ success → servo left (trash) or right (recyclable), back after 1 s
 │      │ failure → classification "unknown" plus classify_error
 │      │ → LED off, publish "classification_complete"
 │      ▼
 │   WAITING_FOR_REMOVAL    read the sensor every 300 ms
 │      │ one reading out of range, or no echo
 │      │ → clear the result, publish "item_removed"
 └──────┘
```

While a classification runs, `loop()` does nothing else: no readings, no
Serial commands, no MQTT traffic. The capture task keeps running at a
higher priority. A classification waits for the first frame that finishes
after it starts (at most 2.5 s), so it never classifies a frame taken
before the item arrived. Events are published only while connected; one
that happens while the bin is offline is dropped.

The servo moves only after a successful classification. With
`SMARTBIN_SERVO_ENABLE=1` (the default) the return to centre is
non-blocking. The lid's mechanics are not documented; from the code, an
item placed on the lid is tipped to one side, and the sensor then sees it
gone, which ends the cycle.

### Memory budget

The classic ESP32 has about 320 KB of data RAM and no PSRAM, so memory has
shaped most firmware decisions (D11, D12). Figures and their evidence:

| What | Bytes | Evidence |
|---|---|---|
| Static RAM, `camera` env | 68,964 | measured from `pio run`, 2026-11-13 (`firmware/README.md` *Envs*), before the servo and signing code; master not re-measured |
| App image | 1,343,233 of a 1,966,080-byte OTA slot (68 %) | same build, same date |
| BearSSL TLS state (static, in `.bss`) | 15,176 | measured with `nm`, 2026-11-13 |
| Frame buffers (heap) | 2 × 12,288 | config default with HTTP off |
| Classifier heap: tensor arena 73,728 + 30,720, resize rows 11,400 | 115,848 | host build of the same TFLM sources, 2026-11-11 |
| Heap that must stay free after the classifier | 20,480 | estimate (`config.h` explains the parts) |
| Free heap after the classifier | about 26,450 | arithmetic from the 2026-11-11 boot, never measured; the signing and servo code came later |
| `loop()` stack; TLS handshake use | 8 KiB; about 4.3 KB | estimate from stack-usage sums |
| First boot, 2026-11-11 (older build, HTTP on) | 119,736 free after HTTP start, largest block 110,580; classifier `ESP_ERR_NO_MEM` | measured on the board |

What matters in practice: in the 2026-11 runs the classifier was ready for
all 67 items (no `NOT_READY` in the logs), so it fitted with that build
(measured, indirectly). The boot log's heap lines from those runs were not
saved to the repo. If you add code that allocates after boot, re-check the
`heap after MQTT connect` and `HEAP AFTER ALL CLASSIFIER ALLOCATIONS` lines
on the board; `firmware/README.md` *First hardware run* lists what to free
first if it stops fitting.

### Build envs and their state

| Env | What | State on master |
|---|---|---|
| `camera` (default) | camera, classifier, SE signing, servo, TLS verification on, HTTP off | ran on hardware in the 2026-11 runs (code of `06212db`; master differs only in the servo centre). A build of `95df687` itself is not recorded |
| `testpattern` | ten embedded JPEGs instead of the camera | built on 2026-11-13; with today's defaults (SE, servo) untested |
| `camera-se` | `-DSMARTBIN_SE_ENABLE=1` | now the same as `camera`, because the SE is on by default since 2026-11-20 |
| `camera-noml` | no classifier; its `lib_deps` lists only the MQTT libraries | **fails to build** (code): `main.cpp` includes the SparkFun ATECC and ESP32Servo headers, which this env does not list. Built on 2026-11-13, before they were added |

Also broken by reading the code: `-DSMARTBIN_SE_ENABLE=0` fails to link,
because `setup()` calls `seProbe()` and `seInfo()` outside the
`#if SMARTBIN_SE_ENABLE` block while `se.cpp` compiles to nothing.

Main compile-time switches (`config.h`; defaults on master):

| Option | Default | Meaning |
|---|---|---|
| `SMARTBIN_HTTP_ENABLE` | 0 | HTTP viewer, stream and API |
| `SMARTBIN_CLASSIFIER_ENABLE` | 1 | on-board model |
| `SMARTBIN_CLASSIFIER_HEAP_RESERVE` | 20 KiB (HTTP off) | heap the classifier must leave free |
| `SMARTBIN_SE_ENABLE` / `SMARTBIN_SE_I2C_ADDR` | 1 / 0x60 | SE probe and signing |
| `SMARTBIN_SERVO_ENABLE` | 1 | servo lid |
| `SMARTBIN_MQTT_TLS_VERIFY` | **1** | verify the broker's certificate (the comment above it in `config.h` still says 0) |
| `SMARTBIN_DETECT_DISTANCE_CM` | 12 | detection range |
| `SMARTBIN_FRAME_WIDTH`, `SMARTBIN_JPEG_QUALITY` | 320, 12 | frame size and JPEG quantiser |
| `SMARTBIN_WIFI_AP_PASSWORD` | empty (open AP) | fallback access point password, set in the git-ignored `include/secrets.h` |

Constants in `main.cpp`, not `config.h`: `TEAM_ID` `"T20"`, port 8883,
keepalive 15 s, `PERIOD_MS` 300,000 (heartbeat), and the state machine's
intervals.

### Provisioning

The Wi-Fi SSID and password and the MQTT host, username and password are
typed into the serial monitor (`pio device monitor -b 115200`) and stored
in NVS, namespace `iot-smartbin`, keys `wifi_ssid`, `wifi_pass`,
`mqtt_host`, `mqtt_user`, `mqtt_pass` (PLAN D15). Commands at boot:
`PROVISION`, `FORGET`. Commands while running: `HELP`, `STATUS`, `PUB`,
`PUBKEY`, `PROVISION`, `FORGET`. `firmware/README.md` *Provisioning over
Serial* has the full walkthrough. The host prompt still says "HiveMQ"; type
the EMQX host name. The security side of this is in
[10.1](#101-device).

### Tests that run without the board

- `python3 firmware/test_host/run.py`: host tests of `se_proto.c` (the
  allowlist), `status_json.cpp` and `bilinear.cpp` (bit-exact against
  TensorFlow's resize). Last recorded run: 2026-11-11, all passing
  (`firmware/README.md` *Host tests*). They do not cover `main.cpp`, the
  servo or the SparkFun signing path. Not run for this file.
- `tools/mock_bin.py`: a PC mock of the HTTP API for the viewer page. It
  does not cover MQTT.

---

## 4. ML model

| | |
|---|---|
| Task | binary: **recyclable** (output < 0.5) or **trash** (≥ 0.5). The dashboard labels the recyclable class "Bottle / Can"; the model itself has only these two classes |
| Architecture | MobileNetV1, width 0.25, ImageNet weights frozen, global pooling and one sigmoid unit (`tinyML/train.py`) |
| Input | the whole 320x240 frame resized to 96x96 RGB (bilinear, half-pixel centres), int8, scale 1, zero point -128 |
| Output | one int8 value, scale 1/256, zero point -128 → probability of trash |
| Ops | MUL, ADD, CONV_2D, DEPTHWISE_CONV_2D, MEAN, FULLY_CONNECTED, LOGISTIC (exactly these are registered) |
| Size | 306,952 bytes, in flash; SHA-256 `440f054f…5bece19c9f`, checked at every boot |
| Runtime | TFLM with ESP-NN's plain-C kernels on the ESP32, in `loop()`; JPEG decoded by the core's TJpgDec one block at a time into the resize, with no full-frame RGB buffer |
| Training data | 57 photos from the bin's camera: 27 recyclable + 21 trash for training, 4 + 5 for validation |
| Training | augmentation (flip, small rotation, zoom), Adam, binary cross-entropy, 25 epochs for the model in use; full-integer export calibrated on training photos |

Evidence: the 25-epoch model classified all 9 validation photos correctly
(*host*, both in TensorFlow and through the firmware's resize on a host
build of TFLM; one trash photo scored 0.531). Nine photos are far too few to
estimate accuracy (`tinyML/README.md` says so). On the board it ran for 67
items in the runs (*measured*), but nobody recorded what the items really
were, so on-device accuracy is **not measured**. Decode and inference times
are printed on the serial log only and were not saved.

Note: `tinyML/output/metadata.json` and `tinyML/output/trash_classifier.tflite`
are the older 5-epoch model (7 of 9 correct). The firmware embeds
`tinyML/output/epochs25/trash_classifier.tflite`.

**To swap the model** (`firmware/model/update_model.py`):

```sh
python3 firmware/model/update_model.py tinyML/output/epochs25/trash_classifier.tflite
pio run -d firmware
```

The script copies the file to `firmware/model/` and rewrites
`model_info.h` (source, size, SHA-256). A retrained model with the same
architecture needs nothing else. A different architecture may need other
ops or a larger arena (constants at the top of `src/classifier.cpp`), and
then the memory budget above has to be checked again on the board. A
model that crashes TFLM at start-up cannot cause a boot loop: a marker in
RTC memory makes the next boot skip the classifier.

---

## 5. Messaging (MQTT)

Contract: [`API.md`](API.md#mqtt) (it lacks the two signing topics, which
are described here).

### Connection

| | |
|---|---|
| Broker | EMQX Cloud Serverless, host `pea88981.ala.us-east-1.emqxsl.com` (typed into the bin with `PROVISION`; also in `flows.json` and `mqtt_logger.py`) |
| Transport | MQTT 3.1.1 over TLS, at most 1.2 (BearSSL has no TLS 1.3), port 8883, SNI sent |
| Broker check | certificate chain to a trust anchor, dates (after SNTP), host name. Anchors: ArduinoBearSSL's 13 built-in roots plus DigiCert Global Root G2 from `mqtt_ca.h` |
| Login | MQTT username and password from NVS; no client certificate |
| Client ID | `smartbin-XXXXXXXX` (low 32 bits of the eFuse MAC, hex) |
| Keepalive | 15 s; the broker declares the bin dead about 22 s after its last traffic |

### Topics

| Topic | Payload | QoS | Retained | Sent when |
|---|---|---|---|---|
| `iot/T20/telemetry` | JSON object (below) | 0 | no | each event, every 300 s (heartbeat), Serial `PUB` |
| `iot/T20/telemetry/sig` | `{"seq":N,"alg":"ES256","sig":"<128 hex>"}` | 0 | no | right after each telemetry message that was sent, if signing is on |
| `iot/T20/status` | `online` | 0 | yes | after each successful connect |
| `iot/T20/status` | `offline` | 1 | yes | by the broker, as the Last Will |
| `iot/T20/status` | `offline` | 0 | yes | by the bin before a planned disconnect (`PROVISION`, `FORGET`) |
| `iot/T20/pubkey` | 128 hex digits: X‖Y of the slot-0 P-256 key | 0 | yes | after each successful connect, if signing is on |

PubSubClient publishes at QoS 0 only, so nothing the bin sends is
acknowledged or retried; only the Last Will is QoS 1.

### Payloads

**Telemetry** (fields in this order; full meanings in `API.md`): `seq`
(from 1 after every boot; it lives in RAM), `distance_cm` (-1 = no echo),
`item_detected`, `led_on`, `classification` (`trash`, `recyclable` or
`unknown`), `trash_probability` (0–1), `rssi` (dBm), `uptime_s`, `event`
(`heartbeat`, `item_detected`, `classification_complete`, `item_removed`,
`manual`), and after a failed classification `classify_error` (`NOT_READY`,
`CAMERA_ERROR`, `NO_FRAME`, `FAILED`, `DISABLED`) plus
`classify_error_detail` for `NOT_READY`. Only `classification_complete`
carries a new prediction. The longest message is 277 bytes.

```json
{"seq":2,"distance_cm":5.80,"item_detected":true,"led_on":false,"classification":"recyclable","trash_probability":0.3398,"rssi":-17,"uptime_s":23,"event":"classification_complete"}
```

**Signature**: `sig` is the ECDSA P-256 signature (r‖s, hex) over the
SHA-256 of the telemetry payload's exact bytes. The ESP32 computes the hash
with mbedTLS; the ATECC608A signs it with its slot-0 key. `seq` repeats the
telemetry's `seq` so the two can be paired. Store and verify the payload
byte for byte: re-serialising the JSON breaks the signature.
`docs/INTEGRATION.md` 5.3 has a Python verifier.

**Public key**: the 64-byte X‖Y as hex, no `04` prefix. It was the same in
both runs (*measured*: one key in both CSV files).

**Heartbeat**: every 300,000 ms of uptime, counted from boot, not from the
connect. One that falls due while disconnected is skipped. In both runs
the heartbeats came exactly 300 s apart by `uptime_s` (*measured*).

---

## 6. Data flow walkthrough: one item

Timings are given only where they were measured.

1. **Detection.** The sensor is read every 100 ms. The second reading in a
   row within 12 cm counts as an item: LED on, `item_detected` published
   (and signed).
2. **Settle.** 300 ms with the LED on (configured, not measured).
3. **Capture and classify.** The classifier waits for the next complete
   frame from the capture task, decodes and resizes it, and runs the model.
   `loop()` is blocked meanwhile.
4. **Act and report.** On success the servo turns left or right and comes
   back after 1 s; the LED goes off; `classification_complete` is
   published with the label and probability, then its signature.
   *Measured:* `item_detected` to `classification_complete` took 1 to 3 s by
   the bin's `uptime_s` (whole seconds) for all 67 items in the runs; most
   took 1 s. The decode/invoke split is not recorded.
5. **Removal.** The sensor is read every 300 ms. The first reading out of
   range ends the cycle: `item_removed`, and the bin waits for the next
   item.
6. **Broker.** EMQX passes each message to its subscribers. The laptop
   dashboard updates its widgets; the logger appends a CSV row. The
   bin→laptop latency is not measured (the payload carries no wall-clock
   time).
7. **Server (once the team connects it).** One EMQX rule per topic posts
   the message, with the publisher's client ID, username and the broker's
   receive time, to `https://147smartbinuci.duckdns.org/ingest/<kind>`.
   Caddy checks and strips the secret header; a Node-RED flow inserts one
   row; PostgreSQL stores `raw_payload` byte for byte, and the view
   `telemetry_signed` pairs the row with its signature.

---

## 7. Dashboard and logging (laptop side)

### Node-RED dashboard (`firmware/nodered/flows.json`)

Runs in Node-RED on a teammate's laptop with Dashboard 2
(`@flowfuse/node-red-dashboard`) and, for the optional e-mail alert,
`node-red-node-email`. After importing, enter the MQTT username and password
in the `EMQX Cloud` broker node (and an SMTP app password in the `e-mail`
node if you want e-mail). Then open
`http://localhost:1880/dashboard/147smartbin`. Steps: `firmware/README.md`
*Cloud (MQTT over TLS)* → *Dashboard*.

| Tab | What |
|---|---|
| 147 Smart Bin cloud dashboard | the bin's page: device status, item detected, LED, distance gauge and text, Wi-Fi RSSI gauge, last prediction (text, trash and recyclable probability gauges, a 1-hour history chart). Three inject nodes feed fake data for testing without the board |
| Lab 5 cloud dashboard | the course template; expects `temp_c`/`press_hpa`, which the bin does not send. Can be disabled |
| Flow 1 | only Node-RED's Docker note |

- Subscribes to `iot/T20/telemetry` and `iot/T20/status` (QoS 1
  subscriptions). It ignores `/sig` and `/pubkey` and does **not** check
  signatures.
- TLS to the broker with "Verify broker (system CAs)".
- **Offline alert**: when the status changes from `online` to `offline` a
  notification stays on the page until dismissed, and goes to the e-mail
  node; "back online" follows. With both tabs deployed, one offline event
  sends two e-mails.
- Evidence: the processing function was checked under Node.js on
  2026-11-13 (*host*); the display changed again on 2026-11-18. Whether the
  dashboard ran during the runs is not recorded.

### CSV logger (`firmware/src/mqtt_logger.py`)

- Python with `paho-mqtt` (v2 callback API) and `certifi`; TLS with
  certificate verification; client ID `T20-python-audit-logger`.
- Subscribes to `iot/#` at QoS 0 and appends one row per message, flushed
  to disk, to `mqtt_logs/telemetry.csv`, `signatures.csv`, `status.csv`
  or `other_messages.csv` (the pubkey goes there). Times are California
  local time from the laptop's clock.
- Login from the environment variables `MQTT_USERNAME` and `MQTT_PASSWORD`.
- Its `temp_c`, `press_hpa` and `pot_pct` columns come from the lab
  template and are always empty; the bin's own fields are only in
  `raw_payload`.
- `firmware/src/analyze_logs.py` (pandas) summarises a `telemetry.csv`:
  sequence gaps per boot, duplicates, durations, detections and
  classification counts.

### The reliability runs (measured)

| | Run 1 | Run 2 |
|---|---|---|
| Logged (laptop clock, PST) | 2026-11-20 22:39 → 2026-11-22 15:04 (about 40 h 25 min) | 2026-11-22 23:52 → 2026-11-26 00:07 (about 72 h 16 min) |
| Telemetry messages | 578, `seq` 1–578, no gaps, no reboot | 975, `seq` 1–975, no gaps, no reboot |
| Signatures | 578, each paired once by `seq` | 975, each paired once by `seq` |
| Items | 31: 25 recyclable, 5 trash, 1 failed (`NO_FRAME`) | 36: 26 trash, 9 recyclable, 1 failed (`CAMERA_ERROR`, 3 min into the run) |
| RSSI | -31 to -11 dBm | -37 to -16 dBm |

Source: `firmware/src/mqtt_logs/` (the folder names say "72h" for both),
counted for this file on 2026-12-01. The signatures were verified against
the published key on the server on 2026-11-30 (all 1,553, `DEPLOY.md`
step 8); this file re-counted the pairing but could not re-run the ECDSA
check. At the start of run 2 the status log shows an `offline` about 22 s
after the previous session's `online`, then a new `online`: most likely the
broker's Last Will after the bin restarted just before the run (timing fits the 15 s
keepalive; inferred). Both runs were at short range from the access point,
judging by the RSSI.

---

## 8. Cloud server

Built and tested on 2026-11-30 (`DEPLOY.md` steps 1–4 and 8).
Everything in this section is *docs*: taken from `DEPLOY.md` and
`INTEGRATION.md`, not re-checked for this file (no network access was
used).

| | |
|---|---|
| Name / address | `147smartbinuci.duckdns.org` (DuckDNS), `108.61.86.86`, IPv4 only |
| Machine | Vultr VC2, US East: 1 vCPU, 1 GB RAM + 2.3 GB swap, 23 GB disk; Debian 13 |
| Load after setup | 438 MiB of 961 MiB RAM, 6.8 GB of disk (measured 2026-11-30) |
| Expected traffic | about 20,000 messages a month (estimate from the run logs) |

### Services and ports

| Service | Listens on | Job |
|---|---|---|
| Caddy 2.6 | public 80, 443 | Let's Encrypt certificate (automatic renewal); `/ingest/*` only with the right `X-Smartbin-Secret` (403 otherwise), header removed before passing on, bodies capped at 64 KB; `/editor/*` to Node-RED's login; anything else 404; HTTP redirects to HTTPS; no access log |
| Node-RED 5.0.9 (Docker, host network) | 127.0.0.1:1880 | `httpNodeRoot` `/ingest`, `httpAdminRoot` `/editor`, one editor login per person, `credentialSecret` set; database login from environment variables |
| PostgreSQL 17 | 127.0.0.1:5432 | database `smartbin`, `scram-sha-256` passwords |
| OpenSSH | public 22 | keys only, no root login; admin user `linuxuser` with sudo |

`ufw` allows 22, 80 and 443 only. Security updates install themselves
(`unattended-upgrades`). Secrets live in root-only files under
`/etc/smartbin/`. No backups (an accepted risk, `DEPLOY.md` step 7).

### Data path and what is pending

| Endpoint | Topic | Table | Built? |
|---|---|---|---|
| `POST /ingest/telemetry` | `iot/T20/telemetry` | `telemetry` | flow pending (team) |
| `POST /ingest/signature` | `iot/T20/telemetry/sig` | `signatures` | flow pending (team) |
| `POST /ingest/status` | `iot/T20/status` | `status` | flow pending (team) |
| `POST /ingest/pubkey` | `iot/T20/pubkey` | `other_messages` | flow pending (team) |

Two pieces are left, both written up step by step in `INTEGRATION.md`:

1. **The four ingest flows** (section 3): `http in` → Function → PostgreSQL
   node (connection from environment variables, as `smartbin_writer`) →
   `http response` 200, plus a Catch → 500. Install
   `node-red-contrib-postgresql` from the editor's palette first.
2. **The EMQX HTTP integration** (section 4): one connector to the server
   with the secret header and **TLS verification on, using
   `docs/emqx-ca.pem`** (Let's Encrypt's two public roots, ISRG Root X1 and
   X2; EMQX has no built-in root list), and one rule plus action per topic,
   with the body left empty so `payload` arrives as an untouched string.

### Database schema (`firmware/db/schema.sql`, PLAN D16)

| Object | Contents |
|---|---|
| `telemetry` | one row per telemetry message: the bin's fields as columns, plus `raw_payload` (TEXT, exact bytes) |
| `signatures` | `seq`, `algorithm`, `signature` (hex r‖s), `raw_payload` |
| `status` | `online` / `offline` |
| `other_messages` | anything else; today only the pubkey |
| view `telemetry_signed` | each telemetry row with its signature: same `seq`, the matching `/sig` topic, arriving within 10 s |
| view `device_pubkey` | the latest message on each `iot/%/pubkey` topic |

Every table has a database-numbered `id` (not `seq`, which restarts on
every boot), `received_at` (the broker's receive time; the logger's for
CSV imports), `received_via` (`emqx-http` or `csv-import`),
`publisher_clientid` and `publisher_username` (filled by the EMQX rule;
NULL for CSV imports), `topic`, `qos` and `retain`.

### Roles and access paths

| Who | How | Can |
|---|---|---|
| Node-RED | `smartbin_writer`, password in a root-only env file | INSERT only |
| Analysts | SSH tunnel to 127.0.0.1:5432 with a restricted key (no shell, port 5432 only), then `smartbin_reader` | SELECT only |
| Admins | SSH key with full shell and sudo; `sudo -u postgres psql`, `SET ROLE smartbin_owner` | everything |
| Flow builders | Node-RED editor login at `https://147smartbinuci.duckdns.org/editor/` | edit flows; can read Node-RED's environment, including the writer password |

The two reliability runs are already in the database, imported from the
CSV files (`received_via = 'csv-import'`): 1,553 telemetry rows, 1,553
signatures, 6 status rows, 5 other messages.

---

## 9. How we got here (short history)

| Date (2026) | Change | Ref |
|---|---|---|
| 11-04 | Scaffold on ESP-IDF; lanes for core, camera, secure element (read-only), viewer + mock | PLAN status |
| 11-07 | Rewrite on PlatformIO + Arduino-ESP32 2.0.17 | D10, `7730518` |
| 11-10 | Model trained (MobileNetV1 0.25, 96x96 int8) | `56390b8`, `0494f8e` |
| 11-11 | Model embedded in the firmware; first boot on the board: camera found, classifier out of memory | D11, `b38ade6` |
| 11-11 to 11-13 | Ultrasonic trigger and LED; MQTT to EMQX Cloud with Serial provisioning; Node-RED flow | D13–D15, `fec3c49`, `337fb95`, `32ff4e5` |
| 11-13 | TLS moved to BearSSL to save heap; HTTP server behind a switch, off | D12, `6051106`, `126f875` |
| 11-14 | Docs aligned; ESP-IDF build output purged from history; PR #1 merged | `16ac212` |
| 11-20 | Servo lid, sensor pins moved to 14/12; ATECC608A signing, broker verification on, logger and analysis scripts | `5d7b32e`, `06212db` |
| 11-20 to 11-26 | Two reliability runs | `22c4219` |
| 11-30 | PostgreSQL schema; VPS built; DEPLOY and INTEGRATION docs; servo centre 95° | D16, `33b4fd8` … `95df687` |

---

## 10. Security

Organised by layer. For each: what is in place, how it works, how we know,
and the gaps. The threat discussion for the original phone↔bin link is in
[`security.md`](security.md) §7–§9; its section *The firmware as built
today* (2026-11-14) is out of date where it says the broker is not
verified and the secure element is not fitted.

### 10.1 Device

**In place.**

- No credentials in the source or the image: they are typed over Serial
  and kept in NVS (*code*).
- The boot log and `STATUS` show passwords only as their length (*code*).
- The Wi-Fi driver writes nothing to flash (`WiFi.persistent(false)`); the
  only flash writes are `PROVISION` and `FORGET` (*code*).
- The HTTP server is off by default (its code is compiled in but never
  started), so the bin has no listening service except mDNS (*code*).

**Gaps and risks.**

- **Physical access = credentials.** NVS is not encrypted, and flash
  encryption and secure boot are off in the Arduino core's prebuilt
  configuration (*docs*: `security.md`, checked against the core 2.0.17
  sdkconfig on 2026-11-14; this build adds no override). Anyone with the
  board and a USB cable can read the Wi-Fi and MQTT passwords out of flash,
  or flash their own firmware.
- **The Serial console has no authentication.** Anyone with a cable can
  run `STATUS` (shows SSID, MQTT host and username in clear), `PUBKEY`,
  `PROVISION` or `FORGET`.
- **`FORGET` may not wipe the old values** from flash (NVS may only mark
  them erased; not checked). Before returning the kit or handing the board
  on, erase the whole flash: `pio run -d firmware -t erase`.
- **Open fallback access point.** If the hotspot join fails, the bin starts
  `smartbin-XXXX` with no password by default (*code*). With HTTP off,
  only mDNS answers there, so little is exposed; with HTTP on, the camera
  stream, snapshots and classify endpoint would be open to anyone in range.
  Set `SMARTBIN_WIFI_AP_PASSWORD` (8–63 characters) in `include/secrets.h`.
- **mDNS advertises an HTTP service on port 80** even with HTTP off, which
  tells the LAN a camera device is there.
- **HTTP, if enabled, has no authentication or TLS** (`security.md` C2).
- **No firmware update path except USB**, and no signed images.
- A bin with no stored credentials waits at the Serial prompt forever
  (Q18): an availability issue, not a confidentiality one.

### 10.2 Secure element (ATECC608A)

**In place.**

- The P-256 private key in slot 0 never leaves the chip; the ESP32 only
  asks for its public key and for signatures (*code*).
- The firmware never locks, writes or generates keys: the only SparkFun
  calls are `begin`, `readConfigZone`, `generatePublicKey(0)` and
  `createSignature` (*code*). The kit is reused, and locking is
  irreversible.
- Signing starts only if the config and data zones read as locked (*code*).
- It works: 1,553 of 1,553 telemetry messages signed and verified
  (*measured*, 2026-11-20 to 11-26).

**Gaps and risks.**

- **PLAN D6 is no longer what the code does.** D6 allows only Info and
  config-zone Reads, enforced by the allowlist in `se_proto.c`. The SparkFun
  library bypasses that allowlist and, per its API (not checked in its
  source here), sends GenKey in public-key mode (computes the public key,
  writes nothing), Nonce in pass-through mode (loads the digest into the
  volatile TempKey) and Sign. None of these is a persistent write, but D6,
  `security.md` §1 and the `se.h` comment need updating, and the owner
  should confirm the change (Q5).
- Who provisioned the chip, and its slot configuration (for example
  whether the key has a use limit), is not recorded in the repo.
- If the in-house probe's checks pass but reading the public key failed,
  `setup()` still turns signing on and would publish an all-zero public
  key (*code*, untested edge case).
- A second task (the camera's re-initialisation after errors) can use the
  shared I2C bus while `loop()` signs. Each I2C transfer is atomic, but an
  ATECC command spans several; an interleaving could make one signature
  fail (*code*, untested; not seen in the runs).

### 10.3 Message signing (application layer)

**In place.** Every telemetry message is followed by an ES256 signature over
its exact bytes (section 5). The database keeps the raw bytes so
signatures can be checked later; `INTEGRATION.md` 5.3 has the verifier.

**Gaps and risks.**

- **Nobody verifies signatures live.** The dashboard ignores them; the
  database only pairs them; verification is a manual script.
- **The public key is trusted on first sight, every time.** The bin
  publishes it retained on each connect, and `device_pubkey` simply takes
  the latest message on `iot/%/pubkey`. Anyone who can publish on that
  topic (on the broker) or POST to `/ingest/pubkey` (with the ingest
  secret) can replace the key and then sign forged telemetry with their
  own key. The key should be pinned: record it once from the bench (Serial
  `PUBKEY`) and compare against that.
- **Replay.** The signature covers only the payload: not the topic, not a
  time, not a boot identifier. `seq` restarts at 1 on every boot, so an old
  (message, signature) pair re-published later still verifies, and the
  10 s pairing window does not detect it.
- **Status and pubkey messages are not signed**, so `online`/`offline` can
  be forged by anyone with publish rights.
- Signatures go out at QoS 0 on their own topic; a lost one leaves an
  unsigned row (none lost in the runs).

### 10.4 Transport (bin ↔ broker)

**In place.**

- TLS (at most 1.2) by BearSSL on port 8883, SNI sent (*code*).
- **The broker is verified** (`SMARTBIN_MQTT_TLS_VERIFY=1`, the default
  since 2026-11-20): the chain must end at one of ArduinoBearSSL's 13
  built-in roots or DigiCert Global Root G2 (`mqtt_ca.h`), be in date and
  name the broker host. The bin does not connect until SNTP has set the
  clock (*code*). This worked against EMQX Cloud during the runs
  (inferred from the default build and the logs).
- Wi-Fi: WPA2 or newer whenever a password is given (the core's minimum).

**Gaps and risks.**

- Several comments and docs still say verification is off by default (K8
  and the docs table in section 11). Only the `#define` in `config.h` is
  right.
- The trust list is 13 public roots wide, not just the broker's CA. That
  is ordinary web PKI; pinning to the broker's chain would be tighter but
  breaks when EMQX changes CA.
- SNTP is unauthenticated: someone who controls the network could set a
  wrong clock and get an expired certificate accepted (low risk).
- The bin may join an open hotspot (an empty password is allowed); TLS
  still protects MQTT, but nothing else on that network is protected.

### 10.5 Broker (EMQX Cloud)

**In place.** Username/password logins, TLS, Last Will, retained status and
key (*docs* and *code*).

**Gaps and risks.**

- **Who owns the deployment, who issues MQTT users, and which ACLs apply
  is not recorded** (Q14). It matters: if the bin, Node-RED and the logger
  share one MQTT user, anyone holding the laptop's login can publish as
  the bin (the client ID is not secret) and replace its public key.
- The logger subscribes to `iot/#`, which on a broker shared with other
  teams would capture their traffic too; whether this deployment is
  team-only is not recorded.
- Whether EMQX Serverless retries HTTP actions when the server is down is
  not checked (`INTEGRATION.md` section 4).

### 10.6 Dashboard and laptop tools

**In place.** Node-RED's broker node verifies the broker (system CAs).
Credentials are entered after import and kept by Node-RED, not in
`flows.json`. The logger verifies the broker (certifi's roots) and reads
its login from environment variables.

**Gaps and risks.**

- Node-RED's defaults (from its documentation; not checked on the
  teammates' laptops): the editor and the dashboard have no login and
  listen on all network interfaces at port 1880. On a shared network
  anyone could open the editor, read the flows and use the stored MQTT
  login through them. Bind Node-RED to `127.0.0.1` (`uiHost` in
  `settings.js`) or set `adminAuth`.
- The e-mail alert needs an SMTP login; the flow's note asks for an app
  password, never a university password.

### 10.7 Server and network (VPS)

All *docs* (`DEPLOY.md`, `INTEGRATION.md`), not re-checked here.

**In place.**

- Only Caddy (80/443) and SSH (22) are reachable; Node-RED and PostgreSQL
  bind to 127.0.0.1; `ufw` enforces it.
- HTTPS with an automatic Let's Encrypt certificate. `/ingest/*` requires
  the `X-Smartbin-Secret` header (403 without it); Caddy strips it before
  Node-RED, caps bodies at 64 KB, starts without `--environ` (which would
  print the secret), and keeps no access log.
- SSH by key only, no root login; analyst keys are restricted to a tunnel
  to port 5432.
- Automatic security updates; Node-RED image pinned to 5.0.9.
- The EMQX connector is to verify the server's certificate with
  `docs/emqx-ca.pem` (once the team sets it up), so the secret is sent
  only to the real server.

**Gaps and risks.**

- **The ingest secret is a static shared bearer token.** Whoever has it can
  insert any row, including a forged public key (see 10.3). Rotate it if it
  leaks (`INTEGRATION.md` section 6).
- **The DuckDNS token is as sensitive as the ingest secret:** whoever can
  move the name can get a valid Let's Encrypt certificate for it and
  receive EMQX's posts, secret included.
- **The Node-RED editor is a public login page** (decision 3 in
  `DEPLOY.md`), and any editor user can read the database writer password
  from Node-RED's environment. Give editor logins only to people who may
  hold the team's credentials.
- `linuxuser` has sudo without a password, so every admin SSH key is a
  root key.
- **One VM, no backups, no redundancy.** Losing the VPS or its disk loses
  the data; messages sent while it or DuckDNS is down may be lost. Accepted
  on 2026-11-30.
- With no access log there is no audit trail of who posted what.
- A reboot after setup has not been tried; services are set to start at
  boot.

### 10.8 Database

**In place.** Local-only listener, `scram-sha-256` passwords, three roles
with least privilege: the writer can only INSERT (cannot read, change or
delete), the reader can only SELECT, the owner is for admin work. Values
reach SQL as parameters (`$1`, `$2`, …), never pasted into the query text
(`INTEGRATION.md` 3.3). `raw_payload` is stored byte for byte. (*docs*;
schema *code*.)

**Gaps and risks.** No backups (above). The `publisher_*` columns come from
the EMQX rule, but a direct POST with the secret can set them to anything,
so they are only as trustworthy as the secret. The tables hold no personal
data beyond MQTT usernames and client IDs.

### 10.9 Credentials: what, where, who

None of these values belong in the repository, issues, chat logs or
screenshots. Server-side secrets are handed out by the project owner
(Stanley, in `INTEGRATION.md`) over a private channel.

| Credential | What it is | Where it lives | Who issues it |
|---|---|---|---|
| Wi-Fi SSID and password | the hotspot the bin joins | bin NVS `iot-smartbin` (`wifi_ssid`, `wifi_pass`), typed with `PROVISION` | whoever runs the hotspot |
| Bin's MQTT host, username, password | the bin's broker login | bin NVS `iot-smartbin` (`mqtt_host`, `mqtt_user`, `mqtt_pass`) | the EMQX deployment's owner (Access Management in the console; Q14) |
| Dashboard MQTT login | Node-RED's broker login | the laptop's Node-RED credentials store, typed into the `EMQX Cloud` node after import | the EMQX deployment's owner |
| Logger MQTT login | `mqtt_logger.py`'s broker login | environment variables `MQTT_USERNAME`, `MQTT_PASSWORD` on the laptop | the EMQX deployment's owner |
| SMTP app password | the e-mail alert's login | the laptop's Node-RED `e-mail` node, typed after import | each sender's own mail account |
| AP password | the fallback access point | `include/secrets.h` (git-ignored), compiled in | whoever builds the image |
| Device private key | the ATECC608A slot-0 key | inside the chip; never readable | course staff, judging by the lab code's "ask a TA" (not recorded) |
| `X-Smartbin-Secret` | EMQX → Caddy shared secret | `/etc/smartbin/caddy.env` (root only); the EMQX connector's header | the project owner |
| `smartbin_writer` password | Node-RED's database login | `PGPASSWORD` in `/etc/smartbin/nodered.env` (root only) | nobody needs to read it |
| `smartbin_reader` password | analysts' database login | `/etc/smartbin/db-reader.pass` (root only) | the project owner |
| `smartbin_owner` password | database admin | `/etc/smartbin/db-owner.pass` (root only) | admins use `sudo -u postgres` instead |
| Node-RED editor logins | one per person | `/etc/smartbin/editor-logins/<name>.pass`; hashes in Node-RED's data | the project owner (`smartbin-editor-user`) |
| Node-RED `credentialSecret` | encrypts stored node credentials on the server | `/etc/smartbin/nodered.env` | nobody needs to read it |
| SSH keys | server access | private half on each laptop; public half in `authorized_keys` | send the owner your public key |
| DuckDNS token, Vultr account | control of the name and the VM | the DuckDNS and Vultr accounts | the account owner |

### 10.10 Repository hygiene

- `.gitignore` covers `firmware/include/secrets.h`, `*.secrets`, build
  output and Python caches (*code*). The tracked files hold no passwords or
  tokens: a pattern scan of tracked files for secret-looking assignments
  and private keys on 2026-12-01 found none. `secrets.example.h` holds
  placeholders only.
- `flows.json` exports carry no MQTT or SMTP passwords (Node-RED keeps them
  separately). The `e-mail` nodes' `token` field holds the library's
  default property path, not a token. The export does name the alert's
  recipient e-mail address and the broker host.
- The public certificates in the repo (`mqtt_ca.h`,
  `DigiCert_Global_Root_G2.pem`, `docs/emqx-ca.pem`) and the device public
  key in the CSV logs are public by design.
- **A Discord webhook URL was once committed in `flows.json`.** It was
  scrubbed from the git history, which was rewritten and force-pushed (on
  2026-11-14 per the project owner; the docs record only that it happened).
  On 2026-12-01 a pattern scan of every commit in this clone found only a
  redacted placeholder in one old commit (checked without reading the
  value).
  **Anyone who cloned before the rewrite still has the real URL**, and so
  does anything they pushed or forked. Unless it has already been done,
  delete and regenerate the webhook in Discord, then delete old clones or
  re-clone.
- The ingest flows the team builds should be exported and committed with
  their connection set to environment variables; check the export for
  `password` before committing (`INTEGRATION.md` 3.5).

### 10.11 Recommendations (not done; in priority order)

1. **Regenerate the Discord webhook** if that has not been done, and
   re-clone any copy made before the history rewrite.
2. **Pin the device public key**: record it once from the bench (`PUBKEY`
   over Serial) and verify signatures against that value, not against
   whatever last arrived on `iot/T20/pubkey`. Then add live verification
   (for example in the telemetry ingest flow, storing a `verified` flag).
3. **Separate MQTT users with ACLs** in EMQX: the bin may publish only on
   `iot/T20/#`; the dashboard and logger may only subscribe. Record the
   owner and the users in QUESTIONS Q14.
4. **Lock down Node-RED on the laptops**: bind to `127.0.0.1` or set
   `adminAuth`.
5. **Bind signatures to time and boot**: add the SNTP time (the clock is
   already set, since verification needs it) or a boot counter kept in NVS
   to the payload, so replays can be detected.
6. **Set an AP password** (`SMARTBIN_WIFI_AP_PASSWORD`) or remove the AP
   fallback, and drop the mDNS HTTP advertisement while HTTP is off.
7. **Wipe boards properly** before returning the kit (`pio run -t erase`).
8. **Keep the EMQX connector's TLS verification on** with
   `docs/emqx-ca.pem` when the team sets it up, and treat the DuckDNS token
   like the ingest secret.
9. **Backups**, if the data starts to matter: a nightly `pg_dump` copied off
   the VPS (`DEPLOY.md` step 7 has the plan). Currently an accepted risk.
10. Longer term, if physical attackers matter (Q7): flash encryption and
    secure boot. Both are off in the prebuilt Arduino core; turning them on
    probably needs an ESP-IDF-based build (estimate).

---

## 11. Known issues, open questions and next steps

### Code issues on master (all *code*, found by reading; re-checked 2026-12-01)

| # | Issue | Effect | Fix |
|---|---|---|---|
| K1 | `camera-noml` `lib_deps` lacks the SparkFun ATECC and ESP32Servo libraries | that env fails to build | add them, or guard the includes |
| K2 | `seProbe()`/`seInfo()` called outside `#if SMARTBIN_SE_ENABLE` | `-DSMARTBIN_SE_ENABLE=0` fails to link | move the calls inside the guard |
| K3 | the SE probe runs twice; `Wire.begin` and `SPI.begin` run twice (kit helpers, then `config.h` pins) | harmless as far as known; the core most likely ignores the second `Wire.begin` (not checked) | keep one set-up path |
| K4 | the camera CS is driven high only after the kit's `iotInitSPI()` has started SPI | the "CS high before SPI" intent is lost; no failure seen | move the CS lines first |
| K5 | `maintainWiFi()` is commented out and `WIFI_RETRY_MS` is unused | none: `wifiKeepAlive()` retries every 10 s | delete the dead code |
| K6 | `madhephaestus/ESP32Servo` has no version pin | a fresh build may pull a different version (D10 asks for exact pins) | pin the version used for the 2026-11 runs (see `.pio/libdeps` on the machine that built it) |
| K7 | `seSigningInit()` overwrites the signing flag without checking that the public key was read | possible all-zero key published | require both |
| K8 | comments out of date: `config.h` (TLS verify "0", SE "off by default"), `main.cpp` (no-verify block "the default"; client ID "iot-T00-…"), `se.h` ("read-only probe" only), `mqtt_ca.h` (`CA WRONG` command) | misleading for readers | update the comments |
| K9 | the logger's `temp_c`/`press_hpa`/`pot_pct` columns are lab leftovers | always empty | drop or replace with the bin's fields |

### Docs that disagree with the code (the code wins)

| Doc | Says | Code on master |
|---|---|---|
| `README.md`, `firmware/README.md` status | 2026-11-13/14 status; "ATECC608A not fitted"; MQTT not run on hardware | SE signing on; two reliability runs done |
| `PLAN.md` D6, `security.md` §1 | SE use is read-only, no GenKey/Nonce/Sign | SparkFun signing path uses them |
| `PLAN.md` D13, `firmware/README.md` *Pins*, `QUESTIONS.md` Q13, `hardware-camera.md` | trigger 26, echo 27, 15 cm | trigger 14, echo 12, 12 cm; servo on 26 |
| `API.md`, `firmware/README.md`, `security.md`, `QUESTIONS.md` Q15 | broker not verified by default | verified by default |
| `API.md` | topics `telemetry` and `status` only | also `telemetry/sig` and `pubkey`; Serial `PUBKEY` |
| `QUESTIONS.md` Q16 | the bin only turns the LED off | the servo sorts the item |
| `firmware/README.md` *Envs* | four envs build | `camera-noml` cannot; `camera-se` = `camera` |
| all docs | no servo | servo on GPIO 26, angles in `config.h` |

### Open questions (`QUESTIONS.md`)

- **Q13**: the ultrasonic sensor model and supply voltage, the echo level on
  GPIO 12, and the LED's purpose. Now also: the servo model and its power.
- **Q14**: who owns EMQX Cloud, which users exist, shared or separate logins.
- **Q5, Q7**: whether chip writes are ever allowed, and which threats the
  team cares about. The signing path already goes past D6.
- **Q16**: partly answered by the servo; confirm the intended behaviour.
- **Q15**: verification is on now; confirm it is what the course expects.
- **Q17, Q18**: the phone viewer's future; what a bin without credentials
  should do at boot.
- Q4 is answered in practice (a lab-kit ATECC608A at 0x60 with locked
  zones, inferred from the code and the runs) but not written down.

### Next steps for the team

1. **Build the four ingest flows** on the server (`INTEGRATION.md`
   section 3), then **set up the EMQX connector and rules** with
   `docs/emqx-ca.pem` (section 4). Run the end-to-end check (section 5).
2. Regenerate the Discord webhook if not done (10.10).
3. Pin the device public key and decide where signatures get verified
   (10.11 items 2 and 5).
4. Fix K1, K2 and K6 so every env builds and the build is reproducible;
   record a fresh `pio run` of master with its RAM and flash figures.
5. Answer Q13 and Q14, and note the servo's wiring and power.
6. Bring `API.md`, `PLAN.md` (D6, D13), `QUESTIONS.md` and
   `firmware/README.md` up to date with the 2026-11-20 changes.
7. Measure what is still unmeasured: on-device accuracy against labelled
   items, decode and inference time, free heap after MQTT connects, and the
   servo cycle on the real lid.
