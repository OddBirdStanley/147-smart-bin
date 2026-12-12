# 147-smart-bin

A smart recycling bin. An ESP32 on the bin notices an item placed on its lid
with an ultrasonic sensor, takes one frame with an Arducam SPI camera,
classifies it as trash or recyclable on the board (TinyML), tilts the lid
towards the matching side with a servo, and reports what happened over MQTT
(TLS) to an EMQX Cloud broker. An ATECC608A secure element signs every
telemetry message. A Node-RED dashboard on a laptop shows the bin live, and a
small VPS (Caddy, Node-RED, PostgreSQL) is built to store every message once
EMQX is connected to it. Streaming the camera to a phone over Wi-Fi is still
in the code, off by default.

This README is the deployment guide: it takes you from parts and accounts to
one complete running instance. It links to the detailed docs instead of
repeating them; [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) explains the
whole system.

## Status (2026-12-12)

**Run on the real hardware** (*measured*: the CSV logs in
`firmware/src/mqtt_logs/`, counted in `docs/ARCHITECTURE.md`):

- The firmware of commit `06212db` (2026-11-20): ultrasonic item detection,
  the on-board classifier, MQTT over TLS to EMQX Cloud and ATECC608A signing,
  from the first item events on 2026-11-20 through two reliability runs
  logged from 2026-11-20 to 2026-11-26. The log folders call both runs
  "72h"; by their timestamps they cover about 40 h and 72 h. Neither run
  rebooted or lost a `seq`. The classifier was ready for all 67 detected
  items (65 labelled; 2 failed with `NO_FRAME` and `CAMERA_ERROR`). All
  1,553 telemetry messages were signed, and all 1,553 signatures verified on
  the server on 2026-11-30.
- Broker certificate verification was on in those runs by inference only: it
  is the build default and the runs connected, but the build flags used were
  not recorded.

**Not run on hardware, or no result recorded:** the servo lid (in the code
since 2026-11-20); a build of master's own firmware (it differs from
`06212db` only in the servo centre angle, 110° to 95° in `95df687`);
on-device accuracy against known items; the HTTP viewer and the
`testpattern` env with today's defaults.

**Database server** (*docs*: `docs/DEPLOY.md`, whose latest state is
2026-11-30): built and tested. SSH takes keys only; PostgreSQL has the schema
and roles; Node-RED and Caddy with HTTPS run; the routes were checked from
outside; the two runs were imported from CSV. **Still pending:** the four
ingest flows (DEPLOY.md step 5) and the EMQX HTTP integration (step 6). A
first EMQX connector attempt failed because it had no CA certificate; the fix
is documented (`68ec700`, `docs/emqx-ca.pem`), but whether the retry with
that CA worked is not recorded. The end-to-end check with the live bin
(step 8) waits for both. A reboot of the server after setup has not been
tried.

**Build problems on master:** env `camera-noml` does not build, and a build
with `-DSMARTBIN_SE_ENABLE=0` does not link
([section 3.3](#33-envs-and-known-build-problems)).

## Repository layout

| Path | What |
|---|---|
| `firmware/` | PlatformIO project (Arduino-ESP32) for the ESP32; build, provisioning, memory and TLS details in [`firmware/README.md`](firmware/README.md) |
| `firmware/include/config.h` | every build option with its default: pins, Wi-Fi, TLS, classifier, servo, secure element |
| `firmware/include/mqtt_ca.h` | the broker's root CA (DigiCert Global Root G2) as a BearSSL trust anchor |
| `firmware/include/secrets.example.h` | template for the git-ignored `secrets.h` (fallback access point password) |
| `firmware/src/` | firmware sources; also the PC-side `mqtt_logger.py`, `analyze_logs.py`, `generate_ca.py`, and `mqtt_logs/` (the two reliability runs) |
| `firmware/model/` | the embedded `.tflite`, its `model_info.h`, and `update_model.py` |
| `firmware/nodered/flows.json` | Node-RED Dashboard 2 flow for the laptop |
| `firmware/db/schema.sql` | PostgreSQL tables and views for the server |
| `firmware/test_host/` | host tests (`run.py`) for the SE protocol, status JSON and resize code |
| `firmware/www/`, `firmware/testpattern/` | the viewer page and the test frames embedded in the firmware |
| `firmware/third_party/` | vendored Arducam register tables and licence notes |
| `tinyML/` | training of the trash/recyclable model (`train.py`, `dataset/`, `output/`) |
| `tools/` | `mock_bin.py`, a PC mock of the bin's HTTP API, and its tests |
| `docs/ARCHITECTURE.md` | the whole system, the evidence for each claim, security, known issues |
| `docs/DEPLOY.md` | database server plan, decisions, risks and the status of each step |
| `docs/INTEGRATION.md` | the team's server how-to: access, ingest flows, EMQX setup, checks, running it |
| `docs/emqx-ca.pem` | Let's Encrypt's roots (ISRG Root X1 and X2) for the EMQX HTTP connector |
| `docs/API.md` | MQTT topics and payload, HTTP API (contract; it lacks the two signing topics) |
| `docs/hardware-camera.md` | camera wiring, power, frame sizes, bring-up log |
| `docs/security.md` | secure element protocol and threat models; its "as built today" part is out of date |
| `docs/PLAN.md` | MVP plan, decisions D1–D16, history |
| `docs/QUESTIONS.md` | open questions for the owner |

Several older docs predate the 2026-11-20 changes (servo, sensor pins,
signing, TLS verification). Where a doc and the code disagree, the code wins;
[ARCHITECTURE.md section 11](docs/ARCHITECTURE.md#11-known-issues-open-questions-and-next-steps)
lists the places. This README follows the code on master.

## System overview

```
 bin: ESP32 DevKitC + camera + ultrasonic sensor + servo + LED + ATECC608A
   │  Wi-Fi (2.4 GHz, STA), MQTT over TLS 1.2, port 8883
   ▼
 EMQX Cloud Serverless  <emqx-host>
   ├──MQTT/TLS──▶ Node-RED Dashboard 2 on a laptop (live view, offline alert)
   ├──MQTT/TLS──▶ mqtt_logger.py on a laptop (CSV files, optional)
   └──HTTP integration: one rule per topic, HTTPS POST + X-Smartbin-Secret header
          ▼
 VPS  https://<subdomain>.duckdns.org  (Debian 13)
   Caddy :443 (:80 redirects): checks the secret, strips it
     └▶ Node-RED 127.0.0.1:1880, POST /ingest/<kind>
          └▶ PostgreSQL 17, 127.0.0.1:5432, database smartbin
```

## Deployment guide

Work through sections 1 to 8 in order; section 9 is optional. Evidence marks
follow `docs/ARCHITECTURE.md`: *measured* (seen on the real bin or server,
with a date), *docs* (taken from another doc and not re-checked), *code*
(read from the code, not run), *estimate*, and *untested* (written for this
guide and never run as written). Everything in angle brackets is yours to
fill in: `<emqx-host>`, `<subdomain>.duckdns.org`, `<server-ip>`, `<admin>`
(the server's admin user), `<name>` (one person's login). Never put a real
password, token, secret or webhook URL into the repository, an issue, a chat
or a screenshot.

## 1. Prerequisites and accounts

**Hardware** (wiring in section 2):

- ESP32 DevKitC with a classic ESP32, 4 MB flash, no PSRAM (`board = esp32dev`)
- Arducam Mini 2MP Plus (OV2640; SPI and I2C)
- an ultrasonic distance sensor with trigger and echo pins (the model used is
  not recorded)
- a hobby servo for the lid, an LED and its series resistor
- an ATECC608A that is already provisioned and locked (section 2.3)
- 4.7 kΩ resistors for I2C pull-ups (recommended), a USB data cable
- a 2.4 GHz Wi-Fi network (WPA2 or open) that lets the bin reach TCP 8883
  and NTP (UDP 123) on the internet

**On your PC:** PlatformIO Core or the PlatformIO IDE for VS Code (the
`espressif32@6.9.0` platform and the libraries download on the first build);
Python 3 for the tools (3.11 only if you retrain the model); `openssl`,
`ssh` and `curl`. Node-RED on the laptop that runs the dashboard.

**Accounts:**

| Account | What you need from it | Used in |
|---|---|---|
| EMQX Cloud | a Serverless deployment, its host `<emqx-host>`, and MQTT logins for the bin and the dashboard (and the logger) | 4, 5, 6, 7.9 |
| DuckDNS | a subdomain `<subdomain>.duckdns.org` pointing at the VPS; its token stays with the account owner | 7.1 |
| VPS provider | a Debian 13 VM, about 1 vCPU, 1–2 GB RAM and 20 GB disk (*estimate* from DEPLOY.md), near the EMQX region, with your SSH public key | 7 |
| SMTP (optional) | an account with an app password for the dashboard's e-mail alert; never a university password | 6 |
| Discord (optional) | a webhook, only if you add a Discord alert yourself: the flow on master has no Discord node | 6 |

Create the EMQX deployment and the bin's login (sections 5.1 and 5.2) before
you provision the bin in section 4: the bin asks for the host, username and
password.

## 2. Hardware and wiring

### 2.1 Pin map

From `firmware/include/config.h` on master (*code*). Every pin can be moved
with a `-D` flag in `platformio.ini` `build_flags`, using the macro in the
table.

| Part | Signal | ESP32 GPIO | Macro | Notes |
|---|---|---|---|---|
| Camera | SCK / MISO / MOSI | 18 / 19 / 23 | `SMARTBIN_PIN_SPI_SCLK`, `_MISO`, `_MOSI` | VSPI, mode 0, 8 MHz (`SMARTBIN_SPI_CLOCK_HZ`) |
| Camera | CS | 5 | `SMARTBIN_PIN_CAM_CS` | GPIO 5 is a strapping pin; it drives the camera's CS input, which should not upset booting (not checked) |
| Camera and ATECC608A | SDA / SCL | 21 / 22 | `SMARTBIN_PIN_I2C_SDA`, `_SCL` | 100 kHz (`SMARTBIN_I2C_FREQ_HZ`; the SE needs ≤ 100 kHz); OV2640 at 0x30, ATECC608A at 0x60; 4.7 kΩ pull-ups to 3.3 V recommended |
| Ultrasonic sensor | TRIG | 14 | `SMARTBIN_PIN_US_TRIG` | |
| Ultrasonic sensor | ECHO | **12** | `SMARTBIN_PIN_US_ECHO` | **strapping pin**, see below; 3.3 V at most |
| LED | anode, through a series resistor | 25 | `SMARTBIN_PIN_LED` | high = on; on while an item is classified |
| Servo | signal | 26 | `SMARTBIN_PIN_SERVO` | 50 Hz, 500–2,400 µs pulses |
| All parts | GND | GND | | one common ground for every part and every supply |

Behaviour (*code*): an item counts as present at **12 cm or less**
(`SMARTBIN_DETECT_DISTANCE_CM`), on two readings in a row 100 ms apart. The
servo rests at **95°**, turns to 50° for trash (left) or 140° for recyclable
(right), and returns after 1,000 ms (`SMARTBIN_SERVO_CENTER`, `_LEFT`,
`_RIGHT`, `_HOLD_MS`). The 95° centre was set for the team's lid in
`95df687`; calibrate the angles for yours. `firmware/README.md` *Pins*,
`docs/hardware-camera.md`, PLAN D13 and QUESTIONS Q13 still say trigger 26,
echo 27 and 15 cm: those are out of date.

**GPIO 12 (echo) is a strapping pin.** The classic ESP32 samples it at reset
to choose the flash voltage. If the sensor holds it high during reset, the
chip selects 1.8 V for the flash, and a module with 3.3 V flash then fails to
boot or to flash. A sensor whose echo idles low is fine; one whose echo
idles high, or a 5 V echo without a divider, is not. (From Espressif's ESP32
documentation, as quoted in ARCHITECTURE.md; not checked on this board. The
runs booted, so the wiring used then was fine.) If you rewire, prefer a
non-strapping input and set `SMARTBIN_PIN_US_ECHO`.

**5 V sensors.** ESP32 GPIOs are not 5 V tolerant. If the ultrasonic sensor
runs on 5 V, put its echo through a divider to 3.3 V (for example 1 kΩ in
series and 2 kΩ to ground). Which supply the team's sensor used is not
recorded (QUESTIONS Q13).

The course kit's `include/iot_pins.h` is the kit's own map, not the bin's.
Wiring kit parts where it puts them would collide with the bin on GPIO 5,
14, 25 and 26.

### 2.2 Power

- **The camera needs a solid supply.** The module is rated for 3.3 V to 5 V
  (`docs/hardware-camera.md` has this from memory of the product page, not
  checked). The team reports that a reading of 2.85 V at the module went
  together with capture timeouts (one observation; it is not in the repo's
  logs). Measure VCC at the module's pins while the bin captures; it should
  not drop below 3.3 V. If it does: use shorter, thicker supply wires and a
  better USB cable and supply, or feed the module from the DevKitC's 5 V pin,
  which is within its rating. Before you switch to 5 V, check with a meter
  that the module's MISO still swings to 3.3 V and not 5 V: hardware-camera.md
  could not confirm its I/O level at 5 V VCC.
- Current (*estimates* from hardware-camera.md and ARCHITECTURE.md): the
  camera draws about 100–200 mA while capturing, on top of the ESP32's Wi-Fi
  peaks of a few hundred mA.
- **Servo.** How the team powered it is not documented; the kit header says
  the kit's servo runs from the 5 V rail. A servo can draw several hundred mA
  when it starts or stalls (*estimate*), and on the ESP32's USB supply that
  can cause brown-out resets. A separate 5 V supply for the servo, with its
  ground tied to the ESP32's, avoids that (*estimate*; not tried on this
  bin).
- How the bin was powered during the reliability runs is not recorded.

### 2.3 The ATECC608A must already be provisioned

The firmware expects a chip that is **already provisioned and locked**: its
config and data zones locked, a P-256 private key in slot 0, and answering at
I2C address 0x60. The signing path calls the SparkFun library at the fixed
address 0x60 from the kit header, and the in-house probe's default
(`SMARTBIN_SE_I2C_ADDR`) is 0x60 too. The team's chip came on the lab kit
(IoT@UCI, team T20), provisioned and locked by the TA. The firmware only
reads the chip: it asks for the public key and for signatures and never
writes, locks or generates a key (*code*).

**Provisioning a blank chip is out of scope for this guide.** Writing the
config zone, locking a zone and generating a key are irreversible. Do not
call SparkFun's `writeConfigSparkFun()`, `lockConfig()`, `lockDataAndOTP()`,
`lockDataSlot0()`, `lock()` or `createNewKeyPair()`, or any other tool that
writes the chip, on a kit part. If the boot log says
`ATECC608A NOT PROVISIONED — ask a TA (do not lock it yourself)`, stop and
ask whoever issued the chip.

Without a usable chip, the default build still runs and publishes no
signatures and no public key (*code*; not tried without a chip). Do not try
to switch the SE code off with `-DSMARTBIN_SE_ENABLE=0`: that build does not
link (section 3.3).

## 3. Build and flash the firmware

### 3.1 Before the first build

1. **Team ID.** Every topic is `iot/<TEAM_ID>/...`, with
   `#define TEAM_ID "T20"` in `firmware/src/main.cpp`. Keep `T20` unless the
   broker is shared with other teams. If you change it, change the same ID in
   the flow's two MQTT-in nodes on the bin's tab (section 6) and in the EMQX
   rules (section 7.9); the database schema works with any ID.
2. **Fallback access point password** (recommended). If the Wi-Fi join
   fails, the bin starts its own access point `smartbin-XXXX`, which is
   **open** by default. Set a WPA2 password of 8 to 63 characters:

   ```sh
   cp firmware/include/secrets.example.h firmware/include/secrets.h   # git-ignored
   $EDITOR firmware/include/secrets.h   # set SMARTBIN_WIFI_AP_PASSWORD
   ```

   Only `SMARTBIN_WIFI_AP_PASSWORD` matters: the bin joins the network it
   was given over Serial (section 4), not the two STA lines in this file.
3. **The broker's certificate.** The bin verifies the broker
   (`SMARTBIN_MQTT_TLS_VERIFY` is 1 by default, whatever the comment above
   it in `config.h` says). It trusts ArduinoBearSSL's 13 built-in roots plus
   DigiCert Global Root G2 from `include/mqtt_ca.h`. Check where your
   deployment's chain ends:

   ```sh
   openssl s_client -connect <emqx-host>:8883 -servername <emqx-host> -showcerts </dev/null 2>/dev/null | grep -E '^ *[0-9]+ s:|^ +i:'
   ```

   If the last `i:` line names DigiCert Global Root G2, or one of the 13
   roots listed in [`firmware/README.md` *Cloud (MQTT over TLS)*](firmware/README.md#cloud-mqtt-over-tls),
   there is nothing to do. Otherwise build a new `mqtt_ca.h` with the
   `brssl` steps in that section. `firmware/src/generate_ca.py` only
   rebuilds the DigiCert G2 header: it checks that certificate's fingerprint
   (and needs `pip install cryptography`).

### 3.2 Build, flash, monitor

From the repository root:

```sh
pio run -d firmware                   # build the default env, camera
pio run -d firmware -t upload         # build and flash it; add --upload-port <port> if there are several
pio device monitor -b 115200          # serial console; Ctrl+C quits; --echo shows what you type
```

On Linux, if the serial port is refused, your user needs access to it (on
Debian and Ubuntu, membership of the `dialout` group). Flashing keeps the
stored credentials; `pio run -d firmware -t erase` wipes the whole flash,
credentials included.

Optional host tests before flashing, with gcc/g++ or clang on the PATH:
`python3 firmware/test_host/run.py` (last recorded pass 2026-11-11; not run
for this README).

### 3.3 Envs and known build problems

| Env | What | State on master |
|---|---|---|
| `camera` (default) | camera, classifier, SE signing, servo, TLS verification on, HTTP off | the code of `06212db` ran on the bin (see Status); a build of master itself is not recorded and was not run for this README |
| `testpattern` | ten embedded 320x240 frames instead of the camera | built on 2026-11-13; untested with today's defaults |
| `camera-se` | adds `-DSMARTBIN_SE_ENABLE=1` | now the same as `camera`, since the SE is on by default |
| `camera-noml` | no classifier | **fails to build.** Confirmed on 2026-12-12 with `pio run -d firmware -e camera-noml`: `fatal error: SparkFun_ATECCX08a_Arduino_Library.h: No such file or directory`. Its `lib_deps` lacks the SparkFun ATECCX08a and ESP32Servo libraries that `main.cpp` includes |

Also:

- **`-DSMARTBIN_SE_ENABLE=0` fails to link** (*code*, not built for this
  README): `setup()` calls `seProbe()` and `seInfo()` outside the
  `#if SMARTBIN_SE_ENABLE` guard, while `se.cpp` compiles to nothing with the
  flag at 0.
- `madhephaestus/ESP32Servo` has no version pin, so a fresh build may get a
  different version than the runs used (which one is not recorded).
- These are K1, K2 and K6 in
  [ARCHITECTURE.md section 11](docs/ARCHITECTURE.md#11-known-issues-open-questions-and-next-steps),
  with the other known code issues. This guide does not fix them.

### 3.4 Windows

See [`firmware/README.md` *Windows*](firmware/README.md#windows): where
PlatformIO puts `pio.exe` and how to add it to `PATH`, naming the COM port
(`--upload-port COM5`, `pio device monitor -b 115200 -p COM5`), the CP210x and
CH340 USB drivers, and short project paths. Nothing has been tested on
Windows.

## 4. Provision the bin over Serial

The Wi-Fi and MQTT credentials are typed into the serial monitor and kept in
the board's NVS flash, never in the source. Full walkthrough:
[`firmware/README.md` *Provisioning over Serial*](firmware/README.md#provisioning-over-serial)
(current, except that it does not list `PUBKEY`).

1. Open the monitor (section 3.2), then press the board's EN (reset) button
   to see the boot from the start.
2. After `=== Smart Bin MQTT Setup ===` the bin waits 3 s for `PROVISION` or
   `FORGET`. A bin with nothing stored goes straight to the prompts and
   **waits there with no timeout**: it does not boot unattended until it has
   been provisioned once.
3. Answer the five prompts, one line each. The bin does not echo what you
   type (add `--echo` to the monitor to see it).

   ```text
   Wi-Fi SSID:                                         <your network>
   Wi-Fi password (leave empty for an open network):   <its password>
   MQTT host (HiveMQ Cluster URL, e.g. ...):           <emqx-host>
   MQTT username:                                      <the bin's EMQX username>
   MQTT password:                                      <its password>
   ```

   The "HiveMQ" in the host prompt is left over from the lab template: type
   the EMQX host. A pasted `mqtts://` or `ssl://` prefix, `:port` or `/path`
   is stripped; the port is always 8883. The values are stored in NVS
   namespace `iot-smartbin` as plain text (there is no flash encryption).
4. The boot continues. Check the boot log for these lines (*code*; the
   first two come before the prompts, the numbers vary, and the camera line
   comes from its own task, so its place varies):

   ```text
   ATECC608A: signing initialized              (signing on; see 2.3 if NOT PROVISIONED or not found)
   frames: 2 buffers of 12288 bytes in ...
   MQTT: TLS verifies the broker: <n> built-in roots + 1 from mqtt_ca.h
   MQTT client ID: smartbin-XXXXXXXX
   wifi: connected, IP ...
   classifier: ready in ... ms: model 306952 bytes ...
   camera: Arducam Mini 2MP Plus (OV2640) ready (...)
   time: clock set by SNTP: ...
   MQTT: connected in ... ms
   ATECC608A public key published
   ```

   Any other outcome: section 10.
5. Then type:
   - `STATUS`: Wi-Fi and MQTT state (`0 CONNECTED`), counters, SE state.
   - `PUBKEY`: prints the device's public key (128 hex digits). Record it
     once in the team's notes, so signatures can later be checked against
     this known key rather than whatever last arrived on `iot/T20/pubkey`
     (section 11).
   - `PUB`: publishes one telemetry message now, with `"event":"manual"`.

| Command | When | What it does |
|---|---|---|
| `PROVISION` | within 3 s at boot, or while running | asks for all five values again and saves them; while running it first publishes `offline`, then reboots after saving |
| `FORGET` | within 3 s at boot, or while running | erases the stored values; the next boot waits at the prompts |
| `HELP`, `STATUS`, `PUB`, `PUBKEY` | while running | as above |

Commands wait while a classification runs. Before handing a board on, erase
the whole flash (`pio run -d firmware -t erase`): `FORGET` may leave the old
values in flash (not checked).

## 5. Broker (EMQX Cloud)

The repository records no click paths for the EMQX Cloud console, apart from
the code comment that MQTT users are under its Access Management tab. Use
EMQX's own documentation for where each setting lives.

### 5.1 Deployment

A Serverless deployment; the team's is in AWS us-east-1. Note its TLS host,
`<emqx-host>`. The bin always uses port 8883 and at most TLS 1.2 (BearSSL has
no TLS 1.3; *code*). The bin connected to EMQX Cloud Serverless this way in
the runs (*measured*). Check the certificate chain against the bin's trust
anchors (section 3.1, step 3).

### 5.2 Logins

Username and password; no client certificates.

| Login | Used by | Entered in |
|---|---|---|
| bin | the bin | `PROVISION` over Serial (section 4); kept in the bin's NVS |
| dashboard | Node-RED on the laptop | the flow's `EMQX Cloud` broker node, Security tab (section 6) |
| logger (optional) | `mqtt_logger.py` | environment variables `MQTT_USERNAME`, `MQTT_PASSWORD` (section 9.2) |

Give each client its own login. Whether the team's deployment uses one
shared login or several is not recorded (QUESTIONS Q14). With a shared
login, anyone who holds the laptop's credentials can publish as the bin and
replace its public key.

### 5.3 Access rules

Recommended (ARCHITECTURE.md 10.11); not recorded as set on the team's
deployment:

| Login | May publish | May subscribe |
|---|---|---|
| bin | `iot/T20/telemetry`, `iot/T20/telemetry/sig`, `iot/T20/status`, `iot/T20/pubkey` | nothing |
| dashboard | nothing | `iot/T20/telemetry`, `iot/T20/status` |
| logger | nothing | `iot/T20/#` |

Keep `iot/T20/status` in the bin's rule: it carries both `online` and the
Last Will `offline`. `mqtt_logger.py` subscribes to `iot/#` (its
hard-coded `MQTT_TOPIC`), which a rule for `iot/T20/#` may not cover: allow
`iot/#` for the logger or change `MQTT_TOPIC` (*untested* either way).

### 5.4 Topics

From `src/main.cpp` (*code*; ARCHITECTURE.md section 5 has the payloads):

| Topic | Payload | QoS | Retained | Sent when |
|---|---|---|---|---|
| `iot/T20/telemetry` | JSON: `seq`, `distance_cm`, `item_detected`, `led_on`, `classification`, `trash_probability`, `rssi`, `uptime_s`, `event`; after a failed classification also `classify_error` and `classify_error_detail` | 0 | no | each event, a heartbeat every 300 s, Serial `PUB` |
| `iot/T20/telemetry/sig` | `{"seq":N,"alg":"ES256","sig":"<128 hex>"}` | 0 | no | right after each telemetry message, if signing is on |
| `iot/T20/status` | `online` / `offline` | 0 (Last Will: 1) | yes | after each connect; `offline` from the broker as the Last Will, or from the bin before `PROVISION`/`FORGET` |
| `iot/T20/pubkey` | 128 hex digits, X‖Y of the slot-0 P-256 key | 0 | yes | after each connect, if signing is on |

The signature covers the exact bytes of the telemetry payload; anything that
re-serialises the JSON breaks it. The HTTP integration to the server is set
up in section 7.9, once the server exists.

## 6. Dashboard (Node-RED on a laptop)

The steps follow `firmware/README.md` *Cloud (MQTT over TLS)* →
*Dashboard*. The flow's processing function was checked under Node.js on
2026-11-13; whether the dashboard ran during the reliability runs is not
recorded (*docs*).

1. Install Node-RED on the laptop (nodered.org). In ☰ → Manage palette →
   Install, add `@flowfuse/node-red-dashboard` (Dashboard 2; 1.36.1 in the
   export) and, for the optional e-mail alert, `node-red-node-email` (5.2.5).
2. ☰ → Import, and select `firmware/nodered/flows.json`.
3. Open the `EMQX Cloud` broker node (double-click an MQTT-in node, then the
   pencil next to the broker). On the Connection tab set Server to
   `<emqx-host>` (the export names the team's deployment); port 8883 and TLS
   with "Verify broker (system CAs)" are already set. On the Security tab
   enter the dashboard's MQTT username and password. An exported flow carries
   no credentials, so every install needs this once.
4. Optional e-mail alert: in the `e-mail` node set the SMTP login (an app
   password) and change the recipient, which the export sets to a team
   member's address. Disable the tab "Lab 5 cloud dashboard" (the course
   template, page `/dashboard/Lab5`): with both tabs deployed, one offline
   event sends two e-mails.
5. Deploy, then open `http://localhost:1880/dashboard/147smartbin`. The three
   inject nodes on the bin's tab (*Test: fake prediction*, *Test: failed
   classification*, *Test: item removed*) exercise the widgets without the
   board.
6. Lock it down: by Node-RED's defaults the editor and the dashboard have no
   login and listen on every interface at port 1880 (*docs*). Set
   `uiHost: "127.0.0.1"` in the laptop's Node-RED `settings.js` (usually
   `~/.node-red/settings.js`), or set `adminAuth`.

**Discord.** The flow on master has no Discord node; an older flow on branch
`MqttToCloudWithCamStreaming` has one with a placeholder URL. If you add a
Discord alert, keep the webhook URL out of the exported flow (for example,
read it from an environment variable with `env.get(...)`): a real webhook URL
once had to be scrubbed from this repository's history.

## 7. Database server (VPS)

The plan, its decisions and accepted risks are in
[`docs/DEPLOY.md`](docs/DEPLOY.md); the team's how-to for the running server
is [`docs/INTEGRATION.md`](docs/INTEGRATION.md). The deployed server's config
files were never committed. Where those two docs give exact commands, they
are used below. Every other file and command block is marked
**Reconstruction: equivalent to the deployed instance, not copied from it.**
The reconstructions follow DEPLOY.md, INTEGRATION.md and the previous
builder's notes, and are *untested as written*.

The result: only ports 22, 80 and 443 are open; Node-RED and PostgreSQL
listen on 127.0.0.1; every secret is generated on the server into a
root-only file under `/etc/smartbin/`, and is never printed.

### 7.1 VPS and DuckDNS name

- Create a Debian 13 VM (Debian 13 packages PostgreSQL 17 and Caddy 2.6):
  about 1 vCPU, 1–2 GB RAM, 20 GB disk (*estimate*), in a region near the
  EMQX deployment, with your SSH public key added at creation. For scale
  (*measured* on 2026-11-30 on the team's server): 1 vCPU, 1 GB RAM plus
  2.3 GB swap and 23 GB disk, with 438 MiB of RAM and 6.8 GB of disk in use
  after setup.
- If the provider has a cloud firewall, allow inbound 22, 80 and 443.
- In DuckDNS, create `<subdomain>.duckdns.org` and set it to `<server-ip>`.
  Keep the token team-only: whoever holds it can move the name, get a valid
  certificate for it, and receive EMQX's posts with the secret.
- Check from your PC: `getent hosts <subdomain>.duckdns.org` prints
  `<server-ip>`.

### 7.2 Base system

Log in with your key as root or as the provider's sudo user.

```sh
sudo apt update && sudo apt full-upgrade -y
sudo apt install -y ufw unattended-upgrades
```

An admin user, unless the provider already made one with your key (the
team's server uses Vultr's `linuxuser`). Reconstruction: equivalent to the
deployed instance, not copied from it.

```sh
sudo adduser <admin>
sudo usermod -aG sudo <admin>
sudo install -d -m 700 -o <admin> -g <admin> /home/<admin>/.ssh
sudo install -m 600 -o <admin> -g <admin> /root/.ssh/authorized_keys /home/<admin>/.ssh/authorized_keys   # or paste your public key line
# Optional, as on the team's server: sudo without a password. Every admin key then is a root key.
echo '<admin> ALL=(ALL) NOPASSWD:ALL' | sudo tee /etc/sudoers.d/90-smartbin-<admin> > /dev/null
sudo chmod 440 /etc/sudoers.d/90-smartbin-<admin> && sudo visudo -c
```

Automatic security updates and the firewall. Reconstruction: equivalent to
the deployed instance, not copied from it.

```sh
echo 'unattended-upgrades unattended-upgrades/enable_auto_updates boolean true' | sudo debconf-set-selections
sudo dpkg-reconfigure -f noninteractive unattended-upgrades
sudo ufw default deny incoming
sudo ufw allow 22/tcp && sudo ufw allow 80/tcp && sudo ufw allow 443/tcp
sudo ufw --force enable && sudo ufw status verbose
```

**SSH by key only.** First log in as `<admin>` with your key in a second
terminal and run `sudo true` there. Keep the first session open until the
check below passes. Then write `/etc/ssh/sshd_config.d/10-smartbin.conf`
(Reconstruction: equivalent to the deployed instance, not copied from it):

```sh
sudo tee /etc/ssh/sshd_config.d/10-smartbin.conf > /dev/null <<'EOF'
# Reconstruction: equivalent to the deployed instance, not copied from it.
PasswordAuthentication no
KbdInteractiveAuthentication no
PermitRootLogin no
EOF
sudo sshd -t && sudo systemctl reload ssh
sudo sshd -T | grep -Ei '^(passwordauthentication|kbdinteractiveauthentication|permitrootlogin) '   # all three: no
```

Debian's `sshd_config` includes `sshd_config.d/*.conf` first, and sshd keeps
the first value it reads, so a `10-` file wins over a provider's later
`50-cloud-init.conf` (from sshd_config(5); not checked on the team's
server). From your PC,
`ssh -o PubkeyAuthentication=no <admin>@<subdomain>.duckdns.org` must now
fail with `Permission denied (publickey)`.

Optional, on a 1 GB VM: npm runs inside the Node-RED container when you
install the PostgreSQL node (7.8), and may need swap. The team's server has
2.3 GB of swap; how it was set up is not recorded. A swap file, for example:

```sh
sudo fallocate -l 2G /swapfile && sudo chmod 600 /swapfile && sudo mkswap /swapfile && sudo swapon /swapfile
echo '/swapfile none swap sw 0 0' | sudo tee -a /etc/fstab
```

**From here to the end of 7.7, work in a root shell: `sudo -i`.**

### 7.3 Secrets

Generated on the server into root-only files and never printed. The project
owner hands each one out over a private channel; INTEGRATION.md
[section 2](docs/INTEGRATION.md#2-access) lists who needs which. The
`caddy.env` line is INTEGRATION.md's own rotation command; the rest is a
reconstruction, equivalent to the deployed instance, not copied from it.

```sh
install -d -m 700 /etc/smartbin /etc/smartbin/editor-logins
(
  umask 077
  for r in owner writer reader; do
    od -An -tx1 -N24 /dev/urandom | tr -d ' \n' > /etc/smartbin/db-$r.pass
  done
  printf 'SMARTBIN_INGEST_SECRET=%s\n' "$(od -An -tx1 -N24 /dev/urandom | tr -d ' \n')" > /etc/smartbin/caddy.env
  {
    printf 'PGHOST=127.0.0.1\nPGPORT=5432\nPGDATABASE=smartbin\nPGUSER=smartbin_writer\n'
    printf 'PGPASSWORD=%s\n' "$(cat /etc/smartbin/db-writer.pass)"
    printf 'NODE_RED_CREDENTIAL_SECRET=%s\n' "$(od -An -tx1 -N32 /dev/urandom | tr -d ' \n')"
  } > /etc/smartbin/nodered.env
)
ls -l /etc/smartbin    # names and sizes only
```

| File | Holds | Read by |
|---|---|---|
| `db-owner.pass`, `db-writer.pass`, `db-reader.pass` | the three database passwords | admins; analysts get the reader's |
| `nodered.env` | `PGHOST`, `PGPORT`, `PGDATABASE`, `PGUSER`, `PGPASSWORD` (the writer), `NODE_RED_CREDENTIAL_SECRET` | Docker Compose, for Node-RED's environment |
| `caddy.env` | `SMARTBIN_INGEST_SECRET` | systemd, for Caddy; the person who sets up the EMQX connector |
| `editor-logins/<name>.pass` | one Node-RED editor password per person | that person |

### 7.4 PostgreSQL

Reconstruction: equivalent to the deployed instance, not copied from it.

```sh
apt install -y postgresql          # Debian 13: PostgreSQL 17
cat > /etc/postgresql/17/main/conf.d/10-smartbin.conf <<'EOF'
# Reconstruction: equivalent to the deployed instance, not copied from it.
listen_addresses = '127.0.0.1'
password_encryption = 'scram-sha-256'
EOF
systemctl restart postgresql
ss -ltnp | grep 5432               # 127.0.0.1:5432 only
```

Debian's `pg_hba.conf` already asks for `scram-sha-256` passwords on
127.0.0.1 and lets the `postgres` user in locally by peer; check
`/etc/postgresql/17/main/pg_hba.conf` if a login below fails.

Copy the schema from your PC:
`scp firmware/db/schema.sql <admin>@<subdomain>.duckdns.org:/tmp/schema.sql`.
Then, on the server, create the roles, the database and the tables. The
passwords reach `psql` on standard input, never on a command line.

```sh
install -D -m 644 /tmp/schema.sql /opt/smartbin/db/schema.sql
cd /
for r in owner writer reader; do
  printf "CREATE ROLE smartbin_%s LOGIN PASSWORD '%s';\n" "$r" "$(cat /etc/smartbin/db-$r.pass)"
done | runuser -u postgres -- psql -q -v ON_ERROR_STOP=1
runuser -u postgres -- createdb -O smartbin_owner smartbin
{ echo 'SET ROLE smartbin_owner;'; cat /opt/smartbin/db/schema.sql; } |
  runuser -u postgres -- psql -q -d smartbin -v ON_ERROR_STOP=1
runuser -u postgres -- psql -q -d smartbin -v ON_ERROR_STOP=1 <<'SQL'
SET ROLE smartbin_owner;
GRANT INSERT ON telemetry, signatures, status, other_messages TO smartbin_writer;
GRANT SELECT ON ALL TABLES IN SCHEMA public TO smartbin_reader;
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT SELECT ON TABLES TO smartbin_reader;
SQL
```

The three grants are the ones in `schema.sql`'s closing comment (*docs*).
Check the privileges: the reader can read, the writer cannot.

```sh
PGPASSWORD="$(cat /etc/smartbin/db-reader.pass)" psql "host=127.0.0.1 dbname=smartbin user=smartbin_reader" -c 'SELECT count(*) FROM telemetry'   # 0
PGPASSWORD="$(cat /etc/smartbin/db-writer.pass)" psql "host=127.0.0.1 dbname=smartbin user=smartbin_writer" -c 'SELECT count(*) FROM telemetry'   # permission denied
```

The writer's INSERT is checked through the endpoints in section 8.2. The
team's server also has a CSV importer (`/opt/smartbin/db/import-csv.sh`)
that loaded the two reliability runs; it is not in the repository, and
importing old runs is optional (DEPLOY.md step 8).

### 7.5 Node-RED in Docker

Which Docker packages the team's server uses is not recorded. Debian 13's
own packages are below; if `docker compose version` fails with them, install
Docker Engine and its compose plugin from Docker's Debian repository
(docs.docker.com/engine/install/debian/) instead. Reconstruction: equivalent
to the deployed instance, not copied from it.

```sh
apt install -y docker.io docker-compose
docker compose version
cat > /etc/docker/daemon.json <<'EOF'
{ "log-driver": "json-file", "log-opts": { "max-size": "10m", "max-file": "3" } }
EOF
systemctl restart docker
install -d -m 755 /opt/smartbin
install -d -m 750 -o 1000 -g 1000 /opt/smartbin/node-red /opt/smartbin/node-red/data   # the image runs Node-RED as uid 1000
```

`/opt/smartbin/compose.yaml`:

```yaml
# Reconstruction: equivalent to the deployed instance, not copied from it.
services:
  node-red:
    image: nodered/node-red:5.0.9
    container_name: node-red
    restart: unless-stopped
    network_mode: host                # no published ports; Node-RED itself binds 127.0.0.1
    env_file: /etc/smartbin/nodered.env
    volumes:
      - /opt/smartbin/node-red/data:/data
```

`/opt/smartbin/node-red/data/settings.js` (settings not named here keep
Node-RED's defaults):

```js
// Reconstruction: equivalent to the deployed instance, not copied from it.
const fs = require("fs");

if (!process.env.NODE_RED_CREDENTIAL_SECRET) {
    throw new Error("NODE_RED_CREDENTIAL_SECRET is missing (/etc/smartbin/nodered.env)");
}

// Editor logins, written by smartbin-editor-user (7.6): bcrypt hashes only.
function editorUsers() {
    try {
        return JSON.parse(fs.readFileSync("/data/editor-users.json", "utf8"));
    } catch (e) {
        return [];   // no logins yet: nobody can open the editor
    }
}

module.exports = {
    uiHost: "127.0.0.1",          // with the host network, only local programs (Caddy) reach it
    uiPort: 1880,
    httpAdminRoot: "/editor",     // the editor, behind adminAuth
    httpNodeRoot: "/ingest",      // the ingest endpoints, behind Caddy's secret check
    flowFile: "flows.json",
    credentialSecret: process.env.NODE_RED_CREDENTIAL_SECRET,
    adminAuth: {
        type: "credentials",
        users: editorUsers()
    }
};
```

Start it and check that it listens on 127.0.0.1 only:

```sh
chown 1000:1000 /opt/smartbin/node-red/data/settings.js
docker compose -f /opt/smartbin/compose.yaml up -d
docker logs --tail 30 node-red     # it should report the server running at http://127.0.0.1:1880/editor/
ss -ltnp | grep 1880               # 127.0.0.1:1880 only
```

Never add a `ports:` section: Docker's published ports bypass `ufw` (from
Docker's documentation). After an edit to `nodered.env` or the image tag,
run `docker compose -f /opt/smartbin/compose.yaml up -d --force-recreate`; a
plain `docker restart node-red` does not reread the env file (*docs*,
INTEGRATION.md).

### 7.6 Editor logins

One login per person. Anyone with an editor login can read Node-RED's
environment from a Function node, the database writer password included, so
give logins only to people who may hold the team's credentials. The team's
server has a helper for this, `/usr/local/sbin/smartbin-editor-user`; the
script below behaves as INTEGRATION.md describes it. Reconstruction:
equivalent to the deployed instance, not copied from it.

```sh
#!/bin/sh
# /usr/local/sbin/smartbin-editor-user: Node-RED editor logins (adminAuth).
# Reconstruction: equivalent to the deployed instance, not copied from it.
# usage: smartbin-editor-user add|reset|remove <name> | list
set -eu
LOGINS=/etc/smartbin/editor-logins
[ "$(id -u)" -eq 0 ] || { echo "run it with sudo" >&2; exit 1; }
cmd=${1:-}; name=${2:-}
case "$cmd" in
  list) ;;
  add|reset|remove) echo "$name" | grep -Eqx '[a-z][a-z0-9_-]{0,31}' || { echo "bad name" >&2; exit 2; } ;;
  *) echo "usage: smartbin-editor-user add|reset|remove <name> | list" >&2; exit 2 ;;
esac
umask 077; mkdir -p "$LOGINS"
tmp=$(mktemp "$LOGINS/.new.XXXXXX"); trap 'rm -f "$tmp"' EXIT
case "$cmd" in add|reset) od -An -tx1 -N16 /dev/urandom | tr -d ' \n' > "$tmp" ;; esac
# The JSON edit and the bcrypt hash run inside the container; the password goes in on stdin.
docker exec -i node-red node -e '
const fs = require("fs"), f = "/data/editor-users.json", [cmd, name] = process.argv.slice(1);
let users = []; try { users = JSON.parse(fs.readFileSync(f, "utf8")); } catch (e) {}
if (cmd === "list") { users.forEach(u => console.log(u.username)); process.exit(0); }
const has = users.some(u => u.username === name);
if (has === (cmd === "add")) { console.error(has ? name + " exists: use reset" : "no login " + name); process.exit(1); }
users = users.filter(u => u.username !== name);
if (cmd !== "remove") users.push({ username: name, permissions: "*",
    password: require("bcryptjs").hashSync(fs.readFileSync(0, "utf8").trim(), 10) });
fs.writeFileSync(f, JSON.stringify(users, null, 1) + "\n", { mode: 0o600 });
' "$cmd" "$name" < "$tmp"
case "$cmd" in
  list) exit 0 ;;
  remove) rm -f "$LOGINS/$name.pass" ;;
  *) mv "$tmp" "$LOGINS/$name.pass" ;;
esac
docker restart node-red > /dev/null
echo "$cmd $name: done; Node-RED restarted"
```

Save it as `/usr/local/sbin/smartbin-editor-user`, run
`chmod 700 /usr/local/sbin/smartbin-editor-user`, then
`smartbin-editor-user add <name>`. The person reads the password with
`sudo cat /etc/smartbin/editor-logins/<name>.pass`, or the owner passes it on
privately. `reset`, `remove` and `list` work as in INTEGRATION.md section 2.
Each change restarts Node-RED, which pauses ingest for a few seconds. The
script assumes that `node`, run in the image's working directory, can load
`bcryptjs`, the hash library Node-RED itself uses (*untested*). If it
cannot, `node-red admin hash-pw` makes the same kind of hash.

### 7.7 Caddy: HTTPS and the secret header

DuckDNS must already point at the server (7.1), and port 80 must be open:
Caddy gets and renews the Let's Encrypt certificate itself.

```sh
apt install -y caddy
systemctl cat caddy | grep -E '^Exec(Start|Reload)='
```

The packaged unit starts Caddy with `--environ`, which prints Caddy's whole
environment, the ingest secret included, to the journal (*docs*). The drop-in
below removes that flag. If `systemctl cat` shows a different `ExecStart`
than the one below, copy yours without `--environ`.

`/etc/caddy/Caddyfile`:

```
# Reconstruction: equivalent to the deployed instance, not copied from it.
<subdomain>.duckdns.org {
	# EMQX's posts: only with the right secret header, which is removed before Node-RED.
	handle /ingest/* {
		@badsecret {
			not header X-Smartbin-Secret {$SMARTBIN_INGEST_SECRET}
		}
		respond @badsecret "missing or wrong X-Smartbin-Secret" 403
		request_body {
			max_size 64KB
		}
		reverse_proxy 127.0.0.1:1880 {
			header_up -X-Smartbin-Secret
		}
	}

	# The Node-RED editor, behind its own login.
	redir /editor /editor/
	handle /editor/* {
		reverse_proxy 127.0.0.1:1880
	}

	handle {
		respond 404
	}
}
```

Caddy fills in `{$SMARTBIN_INGEST_SECRET}` from its environment when it
loads the file, so the Caddyfile holds no secret. There is no `log`
directive, so Caddy keeps no access log.

`/etc/systemd/system/caddy.service.d/smartbin.conf` (create the folder
first: `mkdir -p /etc/systemd/system/caddy.service.d`):

```ini
# Reconstruction: equivalent to the deployed instance, not copied from it.
[Service]
EnvironmentFile=/etc/smartbin/caddy.env
# Refuse to start with an empty secret ($$ keeps systemd from expanding the variable itself).
ExecStartPre=/bin/sh -c 'test -n "$$SMARTBIN_INGEST_SECRET" || { echo "SMARTBIN_INGEST_SECRET is empty" >&2; exit 1; }'
# The packaged command without --environ.
ExecStart=
ExecStart=/usr/bin/caddy run --config /etc/caddy/Caddyfile
```

```sh
(set -a; . /etc/smartbin/caddy.env; caddy validate --config /etc/caddy/Caddyfile)
systemctl daemon-reload && systemctl restart caddy
systemctl status caddy --no-pager
journalctl -u caddy -n 50 --no-pager              # look for the certificate being obtained
exit                                              # leave the root shell
```

Check from your PC (the expected answers are those in INTEGRATION.md
section 1):

```sh
H=https://<subdomain>.duckdns.org
curl -s -o /dev/null -w '%{http_code}\n' $H/                       # 404
curl -s -o /dev/null -w '%{http_code}\n' -X POST $H/ingest/status  # 403
curl -s -o /dev/null -w '%{http_code}\n' $H/editor/                # 200: the editor's login page
curl -s -o /dev/null -w '%{http_code}\n' http://<subdomain>.duckdns.org/   # 3xx: redirect to https
```

A body over 64 KB with the right secret is refused; Caddy 2.6 reports it as
502 (*docs*). Restart Caddy after an edit to `caddy.env`; `systemctl reload
caddy` is enough after a Caddyfile edit.

### 7.8 Ingest flows

Pending on the team's server (DEPLOY.md step 5). Follow
[INTEGRATION.md section 3](docs/INTEGRATION.md#3-ingest-flows-in-node-red-deploymd-step-5)
step by step: it has the Function code and the SQL for each endpoint, tested
on the server as `smartbin_writer` inside a rolled-back transaction (*docs*).
In short:

1. Open `https://<subdomain>.duckdns.org/editor/` and log in.
2. ☰ → Manage palette → Install `node-red-contrib-postgresql` (the doc was
   written against 0.16.2). npm runs inside the container; on 1 GB of RAM it
   can take a minute or two.
3. Add one `postgresql` server config node, with every field read from an
   environment variable: `PGHOST`, `PGPORT`, `PGDATABASE`, `PGUSER`,
   `PGPASSWORD`; SSL off. Never type the values themselves.
4. Build four chains, `http in` → Function → `postgresql` → `http response`
   (200), for POST `/telemetry`, `/signature`, `/status` and `/pubkey`
   (Node-RED adds the `/ingest` itself), plus one `catch` (all nodes) →
   `http response` (500). Deploy.
5. Export the flows and commit them, for example as
   `firmware/nodered/ingest-flows.json`, after checking the file for
   `password`.

### 7.9 EMQX HTTP integration

Pending on the team's deployment (DEPLOY.md step 6). Follow
[INTEGRATION.md section 4](docs/INTEGRATION.md#4-emqx-http-integration-deploymd-step-6).
Its console labels follow EMQX's documentation and were not tried on the
deployment. What to configure:

- **Connector** (HTTP server): URL `https://<subdomain>.duckdns.org`; headers
  `X-Smartbin-Secret: <secret>` and `Content-Type: application/json`; TLS on,
  with server certificate verification on and the CA certificate set to the
  whole of `docs/emqx-ca.pem` (both certificates, BEGIN and END lines
  included); SNI `<subdomain>.duckdns.org` if there is such a field. EMQX has
  no built-in list of roots: without the CA, the connector fails with
  `options incompatible`, `{verify,verify_peer}`, `{cacerts,undefined}`. That
  is what happened on the team's first attempt; whether the retry with the CA
  worked is not recorded. Do not switch verification off instead: the
  connector would then send the secret to anyone who answers for the name.
- The person who sets up the connector reads the secret on the server and
  pastes it straight into the console, never into a chat:
  `sudo sed -n 's/^SMARTBIN_INGEST_SECRET=//p' /etc/smartbin/caddy.env`.
- **Four rules**, one per topic:

  ```sql
  SELECT clientid, username, topic, qos, flags.retain AS retain, payload, publish_received_at
  FROM "iot/T20/telemetry"
  ```

  and the same with `FROM "iot/T20/telemetry/sig"`, `FROM "iot/T20/status"`
  and `FROM "iot/T20/pubkey"`.
- **One action per rule**: the connector, method POST, path
  `/ingest/telemetry`, `/ingest/signature`, `/ingest/status` or
  `/ingest/pubkey`, and the **body left empty**. EMQX then sends every
  selected field as one JSON object, with `payload` as a string, which is
  what the Function code expects (*docs*, from EMQX's documentation). Never
  select `payload.<field>`: EMQX would decode the payload, and the stored
  bytes would no longer match the signature.
- `docs/emqx-ca.pem` holds Let's Encrypt's two roots. Check which CA issued
  your server's certificate with the chain command in INTEGRATION.md
  section 6, and again whenever a renewal makes the connector fail.
- Load: about 20,000 messages a month (*estimate* from the run logs) against
  a free quota of 1 million rule actions a month in older EMQX docs; check
  the console.

### 7.10 Running it

[INTEGRATION.md section 6](docs/INTEGRATION.md#6-running-it-deploymd-step-9)
covers the duties: reboot when `/var/run/reboot-required` exists, upgrade
the pinned Node-RED image by changing its tag, watch the disk, keep DuckDNS
pointing at the server, and rotate the ingest secret and the database
passwords. Section 2 of that doc covers access for teammates: SSH key lines
(including a restricted line that allows only a tunnel to PostgreSQL), the
`smartbin_reader` login, and editor logins.

A reboot after setup was never tried on the team's server. Do one now
(`sudo reboot`), then repeat the `curl` checks of 7.7 and the test of 8.2.
There are no backups; that is an accepted risk (DEPLOY.md step 7 has the
plan, should it change).

## 8. End-to-end check

**8.1 Bin, broker and dashboard.** The boot log ends with `MQTT: connected`
and `ATECC608A public key published` (section 4); `STATUS` shows
`0 CONNECTED`; the dashboard shows the device `online`. Put an item on the
lid, within 12 cm of the sensor. The serial log should show
`bin: item detected!`, `RESULT: <class> (probability: ...)`, `SORTING: ...`,
`servo: returned to center`, `MQTT event published: classification_complete`
and, once the item is gone, `MQTT event published: item_removed`. The LED is
on while the item is classified, and the dashboard shows the new prediction.
The servo movement has no recorded hardware result yet; watch it on the
first items.

**8.2 Server, without the bin** (INTEGRATION.md
[section 5.1](docs/INTEGRATION.md#5-end-to-end-check-deploymd-step-8)):

```sh
read -rs SECRET        # paste the secret; it is not echoed
curl -i https://<subdomain>.duckdns.org/ingest/status \
  -H "X-Smartbin-Secret: $SECRET" -H 'Content-Type: application/json' \
  -d '{"clientid":"curl-test","username":"curl","topic":"iot/T20/status","qos":0,"retain":false,"payload":"online","publish_received_at":1764570000000}'
```

Expect `200` and one new row in `status` with
`publisher_clientid = 'curl-test'`; without the secret line, expect `403`. Do
the same for the other three endpoints, then delete the test rows with the
command in that section.

**8.3 Through EMQX, with the bin running** (INTEGRATION.md section 5.2). As
an admin (`sudo -u postgres psql -d smartbin`) or as `smartbin_reader`
through an SSH tunnel:

```sql
SELECT received_at, publisher_clientid, event, seq FROM telemetry
WHERE received_via = 'emqx-http' ORDER BY id DESC LIMIT 10;
SELECT id, seq, signature IS NOT NULL AS signed FROM telemetry_signed
WHERE received_via = 'emqx-http' ORDER BY id DESC LIMIT 10;
SELECT pubkey_hex FROM device_pubkey;   -- must equal the key PUBKEY printed (section 4)
```

`publisher_clientid` should read `smartbin-XXXXXXXX`, and `retain` should be
true on the status and pubkey rows.

**8.4 Signatures.** Export the signed telemetry and verify every signature
with the Python script in INTEGRATION.md section 5.3.

On the team's instance, 8.2 to 8.4 have not been run with live data: they
wait for 7.8 and 7.9. The verifier passed on the imported CSV data (1,553 of
1,553, *measured* 2026-11-30).

## 9. Optional components

### 9.1 HTTP viewer and stream

Off by default (`SMARTBIN_HTTP_ENABLE=0`). To try it, add a local env to
`firmware/platformio.ini`:

```ini
[env:camera-http]
build_flags = ${env.build_flags} -DSMARTBIN_HTTP_ENABLE=1
```

Then `pio run -d firmware -e camera-http -t upload`. The boot log ends with
`ready: http://smartbin.local/ or http://<ip>/`. The endpoints (`/` viewer,
`/stream`, `/capture`, `/api/status`, `POST /api/classify`) are in
[`docs/API.md`](docs/API.md).

**Memory limit.** Without PSRAM the viewer and the classifier most likely do
not fit together: by arithmetic about 17 KB of heap stays free after the
classifier, against a 32 KiB reserve for one viewer, so expect
`classifier: not ready: ESP_ERR_NO_MEM` (*estimate*;
[`firmware/README.md` *Memory*](firmware/README.md#memory)). Each extra
viewer (`SMARTBIN_STREAM_MAX_CLIENTS`, 1 by default) adds 16 KiB to the
reserve. The HTTP server has no login and no TLS: anyone on the network, or
on an open fallback access point, can watch the camera. Not tried with
today's defaults.

### 9.2 CSV logger and log analysis

`firmware/src/mqtt_logger.py` subscribes to `iot/#` and appends every
message to `mqtt_logs/*.csv` in the current folder; it verifies the broker
with certifi's roots and wrote both reliability runs (*measured*). Its broker
host is hard-coded: set `MQTT_BROKER` in the script to `<emqx-host>` first.
Below, `<repo>` is the path of your clone.

```sh
mkdir -p ~/smartbin-logs && cd ~/smartbin-logs     # keep the CSV files outside the repository
python3 -m venv .venv && .venv/bin/pip install paho-mqtt certifi pandas
read -r MQTT_USERNAME; read -rs MQTT_PASSWORD; export MQTT_USERNAME MQTT_PASSWORD
.venv/bin/python <repo>/firmware/src/mqtt_logger.py    # Ctrl+C stops it
.venv/bin/python <repo>/firmware/src/analyze_logs.py   # reads mqtt_logs/telemetry.csv, writes mqtt_logs/summary.csv
```

The logger uses paho-mqtt's version 2 callback API. Its `temp_c`,
`press_hpa` and `pot_pct` columns are lab leftovers and stay empty; the
bin's own fields are in `raw_payload`.

### 9.3 Retrain or swap the model

From [`tinyML/README.md`](tinyML/README.md), not run for this README. The
dataset folders are `tinyML/dataset/{train,val}/{recycable,trash}/` (the
spelling "recycable" is the folder's). Give `--output` a new folder: the
default overwrites `tinyML/output/`, which keeps the older 5-epoch model for
comparison.

```sh
cd tinyML
python3.11 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python train.py --check-data
KERAS_HOME=.keras .venv/bin/python train.py --epochs 25 --output output/retrain
cd ..
python3 firmware/model/update_model.py tinyML/output/retrain/trash_classifier.tflite
pio run -d firmware -t upload
```

The model on the bin is `tinyML/output/epochs25/` (25 epochs; it got all 9
validation images right, which is far too few to estimate accuracy).
`update_model.py` records the source, size and SHA-256 in
`firmware/model/model_info.h`, and the board checks the SHA-256 at boot. A
retrained model with the same architecture needs no code change. Another
architecture may need other ops or a bigger tensor arena:
`firmware/README.md` *Classifier*.

### 9.4 PC mock of the HTTP API

`tools/mock_bin.py` serves the viewer page and the HTTP API with test frames,
with no ESP32 (Python 3.10+, stdlib only). It does not cover MQTT. Options
are in [`tools/README.md`](tools/README.md).

```sh
python3 tools/mock_bin.py                          # http://127.0.0.1:8080/
python3 -m unittest discover -s tools/tests -v     # its tests
```

## 10. Troubleshooting

**The bin** (log lines from the code):

| Symptom | Likely cause and fix |
|---|---|
| boot stops at the Wi-Fi and MQTT prompts | nothing is stored: provision it (section 4) |
| `camera: capture not done after 2000 ms`; telemetry `classify_error` `CAMERA_ERROR` or `NO_FRAME` | the camera's supply first: measure VCC at the module while it captures (2.2; a 2.85 V reading went with timeouts). Then the wiring and the bring-up table in [`docs/hardware-camera.md`](docs/hardware-camera.md), then a slower SPI clock (`-DSMARTBIN_SPI_CLOCK_HZ=4000000`). For dark scenes, a longer `SMARTBIN_CAPTURE_TIMEOUT_MS` |
| `camera: no ArduChip on SPI: ...` | SPI wiring (CS, SCK, MOSI, MISO) or no power |
| `camera: no answer from the OV2640 at I2C 0x30` | SDA and SCL swapped or loose, or no pull-ups |
| `camera: FRAME TOO BIG, dropped` | a frame over the 12 KiB buffer: raise `SMARTBIN_FRAME_BUF_SIZE` (costs heap) or raise `SMARTBIN_JPEG_QUALITY` (a higher number means smaller frames) |
| resets with a brown-out message, around servo moves or Wi-Fi start | the supply: give the servo its own 5 V supply, use a better USB supply (2.2) |
| the board fails to boot or to flash while the sensor is connected | GPIO 12 held high at reset (2.1) |
| `classifier: not ready: ESP_ERR_NO_MEM`; telemetry `NOT_READY` with `ESP_ERR_NO_MEM` | the heap: is HTTP on (9.1), or does new code allocate memory? The steps under *If it still says not ready* in [`firmware/README.md` *Cloud (MQTT over TLS)*](firmware/README.md#cloud-mqtt-over-tls), in order: trim the persistent arena, smaller frame buffers, mDNS off. The 2026-11 runs fitted (*measured*: no `NOT_READY` in 67 items) |
| `classifier: not ready: ESP_ERR_INVALID_STATE` | the crash guard: the previous boot crashed inside the classifier's start-up; the next boot tries again. After a model swap, see `firmware/README.md` *Memory* |
| `Stack canary watchpoint triggered (loopTask)` | add `SET_LOOP_TASK_STACK_SIZE(12 * 1024);` at file scope in `main.cpp` (`firmware/README.md`) |
| `ATECC608A not found at 0x60` or `se: no ATECC608A answered on the I2C bus` | the Qwiic cable or the address; the bin runs on without signing |
| `ATECC608A NOT PROVISIONED — ask a TA (do not lock it yourself)` | section 2.3; never lock it yourself |

**TLS and MQTT** (the bin logs `MQTT: connect failed after <ms> ms: <state>`,
then one of these):

| Log | Meaning and fix |
|---|---|
| `MQTT: waiting for the SNTP time before connecting` and nothing after it | the network blocks NTP (UDP 123): use another network, or other servers (`SMARTBIN_NTP_SERVER_1`, `_2` in `config.h`) |
| `TLS: not started: the TCP connect failed` | wrong host name, no internet, or the Wi-Fi blocks port 8883 |
| `X509_NOT_TRUSTED` | the broker's chain ends at a root the bin lacks: section 3.1, step 3 |
| `X509_EXPIRED` | the clock, or an expired certificate |
| `X509_BAD_SERVER_NAME` | the host typed at `PROVISION` is not the certificate's name |
| `TOO_LARGE` | a TLS record over the input buffer: `-DBEAR_SSL_CLIENT_IBUF_SIZE=16709` in `build_flags`, never in `build_src_flags` (`firmware/README.md`) |
| `RECV_FATAL_ALERT` | the broker aborted with TLS alert (code − 256): 40 handshake_failure, 112 unrecognized_name |
| state `4 BAD_CREDENTIALS` or `5 UNAUTHORIZED` | the MQTT username or password, or the login's access rules (5.3) |
| the dashboard's broker node does not connect | host, username and password in the `EMQX Cloud` node; the laptop's system CA store |

**The server:**

| Symptom | Likely cause and fix |
|---|---|
| `403` from `/ingest/...` | the secret is missing or differs from `caddy.env`; after a rotation, update the EMQX connector too |
| `502` from `/ingest/...` | a body over 64 KB, or Node-RED not running (`sudo docker ps`, `sudo docker logs --tail 100 node-red`) |
| `404` under `/ingest/` with the right secret | no flow on that path, or an `http in` URL that includes `/ingest` (it must not) |
| `500` from `/ingest/...` | the insert failed, or the body is not the EMQX rule's shape; the response text says which (INTEGRATION.md 3.3) |
| connector: `options incompatible`, `{verify,verify_peer}`, `{cacerts,undefined}` | no CA certificate given: use `docs/emqx-ca.pem` (7.9) |
| connector: unknown CA after a certificate renewal | the chain changed: INTEGRATION.md section 6 |
| Caddy does not start | `sudo journalctl -u caddy -n 100`: an empty secret (the `ExecStartPre` refuses), DNS not pointing at the server yet, or port 80 blocked |
| Node-RED does not start | `sudo docker logs node-red`: `NODE_RED_CREDENTIAL_SECRET` missing (settings.js refuses to start), or the data folder not owned by uid 1000 |

## 11. Security checklist

From [ARCHITECTURE.md section 10](docs/ARCHITECTURE.md#10-security), where
each point is explained.

**The bin**

- [ ] The fallback access point has a password (3.1), or you accept that
  `smartbin-XXXX` is open (with HTTP off, only mDNS answers on it).
- [ ] HTTP stays off on a deployed bin: it has no login and no TLS (9.1).
- [ ] Physical access means credentials: NVS is plain text and the prebuilt
  core has no flash encryption or secure boot, so anyone with the board and a
  USB cable can read the Wi-Fi and MQTT passwords or flash other firmware. The
  serial console has no login (`STATUS` shows the SSID, host and username).
- [ ] Before a board changes hands: `pio run -d firmware -t erase`, not only
  `FORGET`.
- [ ] Nobody writes, locks or generates a key on the ATECC608A (2.3).
- [ ] Known and unfixed: mDNS advertises an HTTP service on port 80 even
  with HTTP off.

**Messages and broker**

- [ ] One MQTT login per client, with access rules (5.2, 5.3).
- [ ] The device public key is recorded once (`PUBKEY`), and signatures are
  checked against that value, not against whatever last arrived on
  `iot/T20/pubkey` or `/ingest/pubkey`.
- [ ] The limits of signing are understood: nobody verifies signatures live;
  a signature covers only the payload, and `seq` restarts at every boot, so
  replays are not detected; status and pubkey messages are not signed.

**Laptops**

- [ ] Node-RED bound to 127.0.0.1, or `adminAuth` set (6).
- [ ] SMTP uses an app password, never a university password.
- [ ] The logger's login lives in environment variables, not in the script.

**Server**

- [ ] Only 22, 80 and 443 are reachable; Node-RED and PostgreSQL listen on
  127.0.0.1 (`sudo ss -ltnp`); the compose file publishes no ports.
- [ ] SSH takes keys only, no root login; analysts get the restricted
  tunnel-only key line (INTEGRATION.md section 2).
- [ ] Every secret lives in a root-only file under `/etc/smartbin/`, was
  generated there, and never went into a chat, an issue, a screenshot or the
  repository.
- [ ] Editor logins go only to people who may hold the team's credentials:
  an editor user can read `PGPASSWORD` from Node-RED's environment.
- [ ] With passwordless sudo, every admin SSH key is a root key.
- [ ] The DuckDNS token is treated like the ingest secret.
- [ ] The EMQX connector keeps TLS verification on, with `docs/emqx-ca.pem`.
- [ ] The ingest secret is a static bearer token: whoever has it can insert
  any row, a forged public key included. Rotate it if it leaks
  (INTEGRATION.md section 6).
- [ ] Caddy's admin API on `localhost:2019` serves the loaded config, the
  secret included, to any local process, Node-RED on the host network too
  (from Caddy's documented defaults; not checked on the team's server).
  Another reason to keep shell accounts and editor logins few.
- [ ] Accepted risks (DEPLOY.md): no backups; messages lost while the VPS or
  DuckDNS is down; a public editor login page; no access log.

**Repository**

- [ ] A Discord webhook URL was committed once and scrubbed from the history.
  Unless it has been done already, delete and regenerate that webhook in
  Discord, and re-clone any copy made before the rewrite.
- [ ] `firmware/include/secrets.h` stays git-ignored; flow exports are
  checked for `password` before they are committed.
