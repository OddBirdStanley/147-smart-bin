# smartbin firmware (ESP-IDF)

Firmware for the smart bin's ESP32. It streams the camera as MJPEG over WiFi,
and serves the viewer page itself. The HTTP API is in [`../docs/API.md`](../docs/API.md).

**Status: uncompiled, untested on hardware.** No ESP-IDF toolchain was
available when this was written. What *was* checked:

- `test_host/run.sh`: the pure-C parts (MJPEG part headers, `/capture` head,
  status JSON, fps meter, JPEG marker check) build with the host gcc
  (`-Wall -Wextra -Werror`, ASan/UBSan) and pass. The sample status documents
  parse as JSON.
- Every firmware `.c` file passes host `gcc -fsyntax-only -Wall -Wextra
  -Werror` against stub headers. The stubs' types and prototypes were extracted
  from the ESP-IDF v5.5.6 and mdns 1.14.1 sources. Three Kconfig variants were
  checked, and the build-time config guards were checked to fire. The stubs are
  not committed. This catches typos and API misuse. It is not a real build.
- `scripts/idf-build.sh --dry-run` prints the expected container commands.

Nothing has run on an ESP32, a phone, or a real network yet.

The firmware needs the other lanes' files to build: `components/arducam` (L2),
`components/secure_element` (L3, including its Kconfig with
`SMARTBIN_SE_ENABLE`), and `main/www/index.html` (L4). They come in when the
lanes are merged.

## ESP-IDF version

Pinned to **ESP-IDF v5.5.6**, the newest stable v5.x tag on 2026-11-04. The
code uses only APIs from that tag: the split driver components
(`esp_driver_i2c`, `esp_driver_spi`, `esp_driver_gpio`), the new
`driver/i2c_master.h`, and `httpd_req_async_handler_begin`. Managed component:
`espressif/mdns ~1.14.1`. The first build writes `dependencies.lock`. Commit it
after a build that works, so later builds resolve the same versions.

## Build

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

PSRAM is off in `sdkconfig.defaults`, because no PSRAM is assumed
(`docs/QUESTIONS.md` Q1). On a board that has it, enable it under
*Component config → ESP PSRAM*. The frame buffers then move there
automatically, and `/api/status` shows `"frame_buf_psram": true`.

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
  `SMARTBIN_CAMERA_FRAME_BUF_SIZE`, in PSRAM if available, otherwise internal
  RAM. A reader holds a reference while it sends a frame, and the capture task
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
  contract: `device.min_free_heap`, `camera.frame_buf_bytes`,
  `camera.frame_buf_psram`.

## Sizes (estimates, not measured)

- **Partition**: *Single factory app (large)*, a 1.5 MB app slot that fits
  2 MB flash. The app is estimated at about 1.0–1.2 MB with WiFi, HTTP, mDNS
  and the secure element library, plus about 71 KB of embedded test frames.
  Check the real size with `idf.py size` after the first build.
- **RAM**: two 64 KB frame buffers (the default) take about 128 KB of internal
  RAM on a board without PSRAM. Each stream worker adds about 4 KB of stack,
  and the HTTP task 6 KB. If the buffers do not fit, `/api/status` shows
  `ESP_ERR_NO_MEM`. Lower *JPEG frame buffer size* in that case. The test
  frames are about 7 KB each.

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
- Boot, WiFi STA join and AP fallback, and mDNS on real networks and phones.
- MJPEG playback in iOS Safari and Android Chrome (PLAN D2).
- Behaviour with slow or disappearing clients, the 503 client cap, and the
  session close after a stream ends.
- Capture speed with real Arducam drivers, and the SPI pin choices above.
- Heap headroom with two 64 KB buffers on a classic ESP32 without PSRAM.
