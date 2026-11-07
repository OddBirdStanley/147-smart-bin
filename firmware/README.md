# smartbin firmware (PlatformIO + Arduino-ESP32)

Firmware for the smart bin's ESP32. It streams the camera as MJPEG over WiFi
and serves the viewer page itself. The HTTP API is in
[`../docs/API.md`](../docs/API.md).

**Status (2026-11-07): builds, never run on hardware.** All three envs build
with no warnings from our files, and the host tests pass. Nothing has run on
an ESP32, a phone or a real network yet; see *Not verified yet* at the end.
The ESP-IDF version this replaces is at tag `esp-idf-final`.

## Toolchain

PlatformIO Core with `platform = espressif32@6.9.0`, which brings the
Arduino-ESP32 core 2.0.17 on ESP-IDF 4.4.7 and the xtensa-esp32 8.4.0
toolchain. Board `esp32dev` (classic ESP32, 4 MB flash, no PSRAM). Only the
core's own libraries are used (SPI, Wire, WiFi, ESPmDNS); there are no
registry libraries to download.

## Build, flash, monitor

From the repository root:

```sh
pio run -d firmware                    # build the default env (camera)
pio run -d firmware -e testpattern     # build another env
pio run -d firmware -t upload          # build and flash the default env
pio device monitor -b 115200           # serial log (Ctrl+C quits)
```

Add `-e <env>` to `upload` to flash another env. Near its end the boot log
prints the address to open, for example `ready: http://smartbin.local/ or
http://192.168.1.50/`. On Windows, see *Windows* below.

## Envs

| Env | What | RAM (static) | Flash (app) |
|---|---|---|---|
| `camera` (default) | Arducam Mini 2MP Plus, secure element off | 47,432 B | 805,705 B |
| `testpattern` | No camera: ten embedded 320x240 JPEGs at about 10 fps, to check WiFi, the viewer and a phone on a bare board | 47,432 B | 866,145 B |
| `camera-se` | `camera` plus the read-only ATECC608A probe | 47,472 B | 808,565 B |

Measured on 2026-11-07 from `pio run` output. RAM is static `.data` +
`.bss` out of 327,680 bytes; the heap figures come only from the boot log
(see *RAM*). Flash is the app image out of a 1,966,080-byte OTA slot
(41–44 %).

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
settings above, pins and bus clocks, and `SMARTBIN_SE_ENABLE` /
`SMARTBIN_SE_I2C_ADDR`. Bad values fail the build with a message naming the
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
only), the frame buffers and the capture task, WiFi, mDNS, HTTP.

- **Capture** (`src/frames.cpp`): one task is the only caller of the camera
  (`src/arducam.cpp`, or `src/testpattern.cpp` in that env). Init is retried
  every 5 s; 5 failed captures in a row put the camera in the error state
  and re-initialise it, except for frames that do not fit the buffer. Two
  buffers of `SMARTBIN_FRAME_BUF_SIZE` (32 KiB at 320x240) are allocated
  before WiFi starts. A viewer holds a reference while it sends a frame and
  the task never overwrites a held buffer, so a slow viewer pauses capture
  for at most its send timeout.
- **HTTP** (`src/http.cpp`): plain lwIP sockets on port 80. `loop()`
  accepts each connection and answers `/`, `/capture` and `/api/status`
  itself. `/stream` gets a task per viewer, up to the cap, so an open stream
  never blocks the other endpoints. Arduino's `WebServer` serves one client
  at a time, and the core's `esp_http_server` (IDF 4.4) cannot hand a
  request to another task, hence raw sockets.
- **Status** (`src/status_json.cpp`): built with `snprintf`, no JSON
  library, host-tested. Extra fields: `device.min_free_heap`,
  `device.largest_free_block` (internal RAM), `camera.frame_buf_bytes`,
  `camera.frame_buf_psram`.
- **Secure element** (`src/se.cpp`, `src/se_proto.c`, env `camera-se`):
  wakes the chip, finds its address and reads Info and the config zone;
  nothing else. See [`../docs/security.md`](../docs/security.md).
- `www/index.html` and, in `testpattern`, `testpattern/*.jpg` are embedded
  with `board_build.embed_files`.

## Flash

Partition table: the core's **`min_spiffs.csv`**: two OTA app slots of
1,966,080 bytes (1.875 MB) each, a 128 KB SPIFFS we do not use, and a 64 KB
core dump partition (the core's build writes core dumps to flash).

Why this one: the firmware uses no filesystem (the page is embedded), so
the 1.375 MB SPIFFS of the core's `default.csv` would be dead space, while
its 1,310,720-byte slots would already be 61 % full with the camera build
(805,705 bytes). `min_spiffs.csv` leaves 59 % of each slot free for later
work such as TLS. Both tables keep two OTA slots, so adding OTA later needs
no re-partitioning. There is no OTA code yet; a serial flash writes the
app to `app0`.

## RAM

Measured: 47,432 bytes of static data (`camera`). Everything else here is
an estimate until the board runs. The boot log prints the internal heap
(free, largest free block, lowest so far) at boot, after the frame buffers,
after WiFi start and after HTTP start; `/api/status` carries the same
figures, and the capture task and each stream task log how much of their
stack was never used.

What takes the heap: the core's 8 KiB `loop()` task (before `setup()`),
then the two frame buffers (2 × 32 KiB by default), a 4 KiB capture task,
WiFi, lwIP and mDNS, and per viewer a 4 KiB task plus TCP and WiFi buffers
while a frame is in flight (about 10–15 KB, an estimate from lwIP's
5,760-byte `TCP_SND_BUF`). Once `setup()` is done, nothing our code
allocates is larger than a 4 KiB task stack. The ESP-IDF version's estimate of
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
status JSON is parsed with Python's `json`. Covers `se_proto.c` (CRC,
packet builder, the read-only whitelist exhaustively, response checks,
config parsing, variant guess) and `status_json.cpp` (exact strings,
escaping, the three `se` shapes, overflow, worst-case size, the API keys).
On 2026-11-07: 595 + 27 checks and 7 JSON documents, all passing on Linux
with gcc 15.2 and clang 21.1 (sanitizers on) and with gcc and
`--no-sanitizers`. Not yet run on Windows or macOS.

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
- `pio run -t upload` and `pio device monitor` themselves.
- Anything on Windows (build, upload, monitor, host tests), and the host
  tests on macOS.
