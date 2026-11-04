# smartbin firmware (ESP-IDF)

Firmware for the smart bin's ESP32. It streams the camera as MJPEG over WiFi,
and serves the viewer page itself. The HTTP API is in [`../docs/API.md`](../docs/API.md).

**Status: uncompiled, untested on hardware.** No ESP-IDF toolchain was
available when this was written. What *was* checked:

- `test_host/run.sh`: the pure-C parts (MJPEG part headers, `/capture` head,
  status JSON, fps meter, JPEG marker check) build with the host gcc
  (`-Wall -Wextra -Werror`, ASan/UBSan) and pass: 56 checks on 2026-11-04.
  The sample status documents parse as JSON.
- Host `gcc -fsyntax-only -Wall -Wextra -Werror` over `main/*.c`,
  `components/board/board.c` and `components/testpattern/testpattern.c`
  against stub headers whose types and prototypes were extracted from the
  ESP-IDF v5.5.6 and mdns 1.14.1 sources. Five Kconfig variants (test
  pattern AP-only; Mini 2MP Plus with the secure element and STA; Mini at
  640x480 with a 32-character SSID; Mini at 1600x1200 with `CONFIG_SPIRAM`;
  8 viewers) all pass, and five build-time guards (SSID and password
  lengths, AP name, socket budget, no camera chosen) were checked to fire.
- The Arducam files, `board.c` and `testpattern.c` also pass
  `-fsyntax-only` against the real v5.5.6 driver headers (FreeRTOS and
  `sdkconfig.h` stubbed). `components/arducam/ov2640_tables.cpp`, the only
  C++ file, passes `g++ -fsyntax-only -pedantic` (gnu++17 and gnu++2b).
- The Mini driver's OV2640 register sequence was compiled on the host
  against a simulated sensor with register banks and compared with
  Arducam's tables write by write. This shows the driver sends what
  Arducam's code sends; it says nothing about how the sensor responds.
- `scripts/idf-build.sh --dry-run` prints the expected container commands.

These host checks are not a build: no linker, no real `sdkconfig`, and the
stubs, the scratch simulation and the check scripts are not committed. They
catch typos and API misuse.

Nothing has run on an ESP32, a phone, or a real network yet.

The other lanes' parts are in this tree: `components/arducam` (L2),
`components/secure_element` (L3; left out of the build unless
`SMARTBIN_SE_ENABLE` is set), and `main/www/index.html` (L4).

## ESP-IDF version

Pinned to **ESP-IDF v5.5.6**, the newest stable v5.x tag on 2026-11-04. The
code uses only APIs from that tag: the split driver components
(`esp_driver_i2c`, `esp_driver_spi`, `esp_driver_gpio`), the new
`driver/i2c_master.h`, and `httpd_req_async_handler_begin`. Managed component:
`espressif/mdns ~1.14.1`. The first build writes `dependencies.lock`. Commit it
after a build that works, so later builds resolve the same versions.

## Build

### In the owner's bwrap box (chosen toolchain)

`cam/idfbox.sh` lives outside this repo, next to `gpxbox.sh`. It runs ESP-IDF
v5.5.6 inside bubblewrap. `$HOME` is hidden, the environment is cleared, and the
network is on only for `install` and `deps`. Its header has the full policy.

```sh
cd ~/Desktop/work/cam
./idfbox.sh selftest        # prove the confinement holds
./idfbox.sh install         # once: ESP-IDF + tools into ~/.local/share/idfbox
./idfbox.sh deps            # once per dependency change: fetch espressif/mdns
./idfbox.sh build           # offline
./idfbox.sh size            # offline; RAM/flash use per component
./idfbox.sh flash-monitor   # offline; auto-detects /dev/ttyUSB* or /dev/ttyACM*
```

Each run is logged to `~/.local/share/idfbox/logs/latest-<cmd>.log`. As of
2026-11-04 it has never been run for real.

### In a container (podman or docker)

```sh
scripts/idf-build.sh                         # build for the target in sdkconfig (default esp32)
scripts/idf-build.sh --target esp32s3        # switch chip (resets sdkconfig), then build
scripts/idf-build.sh --device /dev/ttyUSB0   # build, flash, then serial monitor (Ctrl+] quits)
scripts/idf-build.sh -- menuconfig           # any idf.py command
```

It uses `docker.io/espressif/idf:v5.5.6` and runs as your user, so the build
output stays yours. With podman, the serial port is meant to work through
`--group-add keep-groups` (untested; it needs the crun runtime), so your user
must be in the port's group (`dialout` or `uucp`).

### Native

```sh
git clone -b v5.5.6 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf-v5.5.6
~/esp/esp-idf-v5.5.6/install.sh esp32,esp32s3,esp32c3
. ~/esp/esp-idf-v5.5.6/export.sh

cd firmware
idf.py set-target esp32          # or esp32s3 / esp32c3; this resets sdkconfig
idf.py menuconfig                # camera model, pins, WiFi (see below)
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

The serial log prints the address to open, for example
`Open http://smartbin.local/  or  http://192.168.1.50/`.

## WiFi credentials

Credentials never go in a committed file.

```sh
cd firmware
cp sdkconfig.secrets.example sdkconfig.secrets   # git-ignored
$EDITOR sdkconfig.secrets
rm -f sdkconfig                                  # defaults only apply when sdkconfig is regenerated
idf.py build
```

The top `CMakeLists.txt` adds `sdkconfig.secrets` to `SDKCONFIG_DEFAULTS` when
the file exists. You can also type the values in `idf.py menuconfig` →
*Smart bin: network & stream*. They then land in `sdkconfig`, which is also
git-ignored.

WiFi behaviour:

- If the STA SSID is set, the bin joins that network, waiting up to
  `SMARTBIN_WIFI_STA_TIMEOUT_S` (default 15 s). With a password, it accepts
  only WPA2 or newer.
- If that fails, or no SSID is set, the bin starts its own access point,
  `smartbin-XXXX`, where XXXX is the end of the MAC. The viewer is then at
  `http://192.168.4.1/`.
- An empty AP password gives an **open** AP, and the log shows a large warning.
  A password of 1–7 characters fails the build.
- If STA has joined and later drops, the bin keeps retrying in the background.
  It does not fall back to AP until the next reboot.
- mDNS answers `<hostname>.local` and advertises `_http._tcp`. Some phones,
  older Android versions in particular, do not resolve `.local`. Use the IP
  there.

## Camera model and pins

All of these are in `idf.py menuconfig`:

| Menu | What |
|---|---|
| *Smart bin: camera* | Model: Arducam Mini 2MP Plus (default) or the test pattern (no camera needed). Also frame size, JPEG quality, and frame buffer size (two buffers are allocated). The Arducam Mega driver was removed; it is in git history at a178ea9. |
| *Smart bin: board wiring* | SPI host (2 or 3), SCLK/MISO/MOSI/CS GPIOs, SPI clock, I2C port, SDA/SCL GPIOs, I2C clock, internal pull-ups. |
| *Smart bin: network & stream* | Hostname, STA/AP WiFi, max stream viewers (default 2), per-frame send timeout. |
| secure element menu (L3) | `SMARTBIN_SE_ENABLE` (default **off**: the chip is not fitted yet; when off, no chip code is built), `SMARTBIN_SE_I2C_ADDR`. |

Things to check when choosing pins:

- **ESP32-C3** has only SPI2 and I2C port 0. Selecting SPI3 or I2C port 1 fails
  the build with a message that says so.
- **Classic ESP32**: GPIO 34–39 are input only. GPIO 6–11 belong to the flash.
  The default pins 18/19/23/5 are the IOMUX pins of SPI3 (VSPI). With the
  default host 2 they are routed through the GPIO matrix. That should be fine
  at the default 8 MHz, but it is not verified.
- **ESP32-S3** modules with octal PSRAM use GPIO 35–37.
- If `board_init` rejects a pin, the log names the Kconfig symbol, and the
  device keeps running. The test pattern does not need any bus.

`sdkconfig.defaults` sets the target to `esp32`, 4 MB of flash, and leaves
PSRAM off: the owner's board is a classic ESP32 with 4 MB of flash and no
PSRAM (`docs/QUESTIONS.md` Q1).
On a board that has PSRAM, enable it under *Component config → ESP PSRAM*.
The frame buffers then move there, and `/api/status` shows
`"frame_buf_psram": true`.

## How it works

`app_main` runs, in order: NVS, `board_init` (I2C master bus and SPI bus),
`se_init` (only when `SMARTBIN_SE_ENABLE`, and failures are ignored), camera
task, WiFi, mDNS, HTTP.

- **Capture** (`camera_task.c`): one task is the only caller of the camera
  driver. If init fails, the error shows in `/api/status` and init is retried
  every 5 s. After 5 failed captures in a row, the camera goes into the error
  state and is re-initialised. The exception is frames that are too large
  (`ESP_ERR_INVALID_SIZE`): there a re-init would not help. The task counts
  frames and dropped frames, and measures fps over the last 3 s.
- **Frame broker** (`frame_broker.c`, PLAN D8): two buffers of
  `SMARTBIN_CAMERA_FRAME_BUF_SIZE`, allocated before WiFi starts, in internal
  RAM (in PSRAM only when the build enables it). A reader holds a reference while it sends a frame, and the capture task
  never overwrites a held buffer. With two buffers, a slow viewer slows capture
  down for everyone, until its send timeout (default 5 s per frame) drops it.
- **HTTP** (`http_server.c`): `/`, `/stream`, `/capture`, `/api/status` on
  port 80.
  - `/stream` does not block the other endpoints. Its handler claims one of
    `SMARTBIN_STREAM_MAX_CLIENTS` worker tasks, passes the request on with
    `httpd_req_async_handler_begin()`, and returns. The server task stays free
    for the other endpoints.
  - Each viewer gets every new frame at most once.
  - Over the cap: `503`, `Retry-After: 2`, body `viewer limit reached`.
  - Camera in error: `503`, body `camera error` (for `/stream` and `/capture`).
  - Stream parts are written raw, without chunked encoding, exactly as in
    `docs/API.md`. The stream ends when the connection closes.
- **Status**: the JSON is built with `snprintf` in `status_json.c`, so cJSON is
  not needed and the code can be tested on the host. Fields beyond the API
  contract: `device.min_free_heap`, `device.largest_free_block` (internal
  RAM), `camera.frame_buf_bytes`, `camera.frame_buf_psram`.

## Sizes (estimates, not measured)

- **Flash and partitions**: 4 MB of flash (the owner, 2026-11-04, Q1) and
  ESP-IDF's built-in *Two large size OTA partitions* table
  (`partitions_two_ota_large.csv`): two 1700K app slots, no factory app.
  Why two OTA slots now: changing the partition table later means
  re-flashing every board over serial, and 4 MB holds two slots that are
  each bigger than the 1.5 MB factory slot used before. There is no OTA code
  yet; the first serial flash writes the app to `ota_0` and an empty
  `otadata`, and the bootloader then boots `ota_0`. About 540 KiB at the end
  of the flash stay unused (worked out by hand from the CSV, not with
  ESP-IDF's tools).
- **App size**: estimated at about 1.0–1.2 MB of code with WiFi, HTTP and
  mDNS (the secure element code is left out by default), plus 80 KB of
  embedded files (70.9 KB of test frames, 9.3 KB viewer page, measured on
  the files) and at most 4 KB of OV2640 tables (985 entries of 4 bytes,
  373 of them in the tables used): about 1.1–1.3 MB in all, so
  each 1,740,800-byte slot keeps about 0.4–0.6 MB (roughly a quarter to a
  third) free. These are estimates. The build checks the real figure: it
  prints the free share of the smallest app slot, warns below 5 % and fails
  if the app does not fit. `idf.py size` gives the breakdown.
- **RAM**: see the next section.

## RAM budget (estimated)

Classic ESP32 with 320 KB of DRAM and no PSRAM, default settings (320x240,
two 32 KiB frame buffers, 2 viewers). **Every figure below is an estimate**;
nothing has been measured on the board. The boot log prints the real numbers
four times: `heap at boot`, `after the frame buffers`, `after WiFi start`
and `after HTTP start`, each with the free internal heap, the largest free
block and the lowest free heap so far. `/api/status` carries `free_heap`,
`min_free_heap` and `largest_free_block`. The camera task and each stream
worker also log how much of their stack was never used.

The owner gave the board's RAM as "320 KB" (Q1). That most likely matches
the classic ESP32's 320 KB of DRAM, out of 520 KB of SRAM in total
(ESP-IDF v5.5.6 `docs/en/api-guides/memory-types.rst`: "520 KB of available
SRAM (320 KB of DRAM and 200 KB of IRAM)"; at most 160 KB of it can hold
static data, the rest is heap only). It is the chip's total, not what is
free: the ROM, the app's static data, the start-up tasks, WiFi and lwIP
all take their share before this firmware's buffers do. The rest of this
section starts from those 320 KB.

Where the heap comes from (ESP-IDF v5.5.6 `heap/port/esp32/memory_layout.c`
and `esp_system/ld/esp32/memory.ld.in`): the ESP32's internal data RAM,
0x3FFAE000–0x40000000 (328 KiB of addresses; the docs' figure is 320 KB),
minus a few KB the ROM keeps, minus the app's static `.data` and `.bss`.
That leaves four separate heap regions: about 6 KB below the static data,
the main DRAM region from the end of `.bss` to 0x3FFE0000, and two D/IRAM
regions split by a ROM reservation, 15,072 bytes and 113,840 bytes
(0x3FFE4350–0x40000000). No single allocation can be larger than the main
DRAM region or the 113,840-byte one, whichever has the bigger free block.

| Item | Size | Source |
|---|---|---|
| Static `.data` + `.bss` of this app | 40–60 KB (guess) | `idf.py size` gives the real figure |
| Free heap when `app_main` starts | 250–280 KB (estimate) | the regions above, minus the start-up tasks (idle, IPC, esp_timer 3.5 KB, main 4 KB) |
| Frame buffers | 2 × 32 KiB = 64 KiB | `SMARTBIN_CAMERA_FRAME_BUF_SIZE` default at 320x240 |
| Camera task, SPI bounce buffer, bus drivers | 4 KiB stack + 4 KiB DMA buffer + about 1 KB | `camera_task.c`, `arducam_spi.c` |
| WiFi and lwIP, idle | 50–70 KB (estimate) | 10 static RX buffers × 1.6 KB, WiFi task 6 KiB, lwIP task 3 KiB, event task 2.3 KiB (Kconfig defaults, `esp_wifi.h`, `wifi.rst`), plus driver state (guess) |
| HTTP server | 6 KiB stack + about 3 KB of sessions and scratch (estimate) | `http_server.c` |
| Stream workers | 2 × 4 KiB stacks + about 1 KB per open stream | `http_server.c` |
| mDNS | 4 KiB task stack + 3–5 KB of state (estimate) | mdns `MDNS_TASK_STACK_SIZE` |
| Per viewer while frames are in flight | up to about 10–15 KB (estimate) | lwIP `TCP_SND_BUF` 5,760 bytes, plus WiFi TX copies of 1.6 KB each |

Totals (estimates): about **80–130 KB free after HTTP start**, and about
**50–110 KB at the low point while two viewers stream**. For comparison,
Espressif's own ESP32 table in `docs/en/api-guides/wifi.rst` (v5.5.6) lists
144.5 KB available while iperf runs at its *Default* rank, which uses
bigger WiFi and TCP buffers than this firmware.

Largest free block: the frame buffers are allocated first, before WiFi,
from the main DRAM region. WiFi and the rest then also prefer that region,
because plain DRAM has the higher allocation priority for 8-bit memory
(`memory_layout.c`). So the largest free block after WiFi is probably in
the 113,840-byte D/IRAM region, about 60–110 KB (estimate). After boot the
firmware allocates nothing bigger than about 4 KB, so this matters only as
a fragmentation sign.

Expected OV2640 JPEG sizes (estimates, scene and quality dependent):
320x240 about 5–15 KB, 640x480 about 15–40 KB. These are L2's estimates
in `docs/hardware-camera.md`. They agree with esp32-camera's default JPEG
buffer of width × height / 5 (15 KiB at 320x240, 60 KiB at 640x480,
`driver/cam_hal.c`), which is meant to hold a whole frame. The 7 KB test
pattern frames are synthetic and say nothing about the camera.

Defaults chosen from this:

- Frame buffer: 32 KiB at 320x240 (about twice esp32-camera's sizing),
  48 KiB at 640x480, 64 KiB at the larger sizes. With 2 × 64 KiB the
  estimate drops to about 15–65 KB free after HTTP start, too little to
  stream reliably, so 800x600 and 1600x1200 need PSRAM in practice.
- Viewers: 2, unchanged. Each one costs about 4 KiB of stack plus up to
  10–15 KB of buffers in flight, so without PSRAM more than 3 is unlikely
  to fit (estimate).
- Stacks: unchanged (camera 4 KiB, stream workers 4 KiB, HTTP 6 KiB, main
  4 KiB). The logged stack figures will show whether they can shrink.
- WiFi and lwIP stay at the ESP-IDF defaults. If the heap turns out tight,
  `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` 10 → 6 saves 6.4 KB (`wifi.rst`).

If a frame buffer cannot be allocated, the boot log names the largest free
block, `/api/status` shows `ESP_ERR_NO_MEM`, and the rest keeps running.
Lower *JPEG frame buffer size* in that case.

## Host tests

```sh
firmware/test_host/run.sh
```

The tests need gcc. They use python3 only to parse the sample JSON, if it is
installed. Everything is built in a temporary directory that is removed
afterwards, with no network.

## Not verified yet

- Any build with the real toolchain: compile, link, the size of the app, and
  `idf.py size`.
- The flash layout on the board: that the app fits a 1700K OTA slot with
  room to spare, and that the board boots it from `ota_0` (4 MB flash, two
  OTA slots, no OTA code yet).
- Boot, WiFi STA join and AP fallback, and mDNS on real networks and phones.
- MJPEG playback in iOS Safari and Android Chrome (PLAN D2).
- Behaviour with slow or disappearing clients, the 503 client cap, and the
  session close after a stream ends.
- Capture speed with real Arducam drivers, and the SPI pin choices above.
- Every figure in *RAM budget (estimated)*: heap headroom, the largest free
  block, stack use, and the JPEG frame sizes.
