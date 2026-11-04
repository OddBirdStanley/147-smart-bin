# 147-smart-bin: MVP plan

**MVP goal:** watch the bin's camera live on a phone over WiFi.

**Not in the MVP:** object classification, what the bin does with a scan result,
TLS (it is explored but not wired in), OTA, and a provisioning UI.

## Architecture

```
            bin                                   phone
 ┌────────────────────────────────┐
 │ ESP32                          │  WiFi   any browser
 │  ├ SPI ── Arducam (camera)     │ ──────▶ http://smartbin.local/  (or the IP)
 │  ├ I2C ── Arducam SCCB (Mini)  │
 │  ├ I2C ── ATECC608A            │
 │  └ HTTP :80  /  /stream        │
 │              /capture          │
 │              /api/status       │
 └────────────────────────────────┘
```

WiFi joins your network (STA) when credentials are configured. If it fails, or no
credentials are set, the bin opens its own access point (AP).

## Decisions (lead, 2026-11-04; all revisable)

| # | Decision | Why |
|---|---|---|
| D1 | ESP-IDF (C), the newest v5.x stable, pinned in `scripts/`. Not Arduino. | First-class ATECC608A support (esp-cryptoauthlib, esp-tls secure-element hooks). Kconfig handles the hardware we don't know yet. |
| D2 | MJPEG over HTTP | Phone browsers play it in an `<img>` with no app. Not yet tested on a real phone. |
| D3 | The ESP32 serves the viewer page itself, as one file with no external resources | It works on the bin's own AP with no internet. |
| D4 | Unknown hardware details are Kconfig options with defaults, not blockers | See `QUESTIONS.md`. |
| D5 | A test-pattern camera, plus a PC mock of the API | The whole path runs with no camera, and the viewer runs with no ESP32. |
| D6 | ATECC608A use is read-only: no zone writes, no lock, no key generation anywhere in code | Locking is irreversible. That is the owner's call. |
| D7 | `board` owns one I2C bus (new `i2c_master` driver) and one SPI bus | Camera SCCB and the ATECC608A probably share I2C. The legacy and new I2C drivers abort if both are linked. |
| D8 | Frame broker: one capture task fills two buffers, and stream clients read the latest frame | The camera FIFO is single-reader. Drivers are never called concurrently. |
| D9 | Hardware as answered on 2026-11-04: classic ESP32 with no PSRAM, Arducam Mini 2MP Plus, the DevKitC default pins, 3.3 V. The ATECC608A is not installed, so the secure element is off by default and its code is left out of the build. The Mega driver is removed (it is in git history at a178ea9). | The owner's answers to Q1–Q4. |

## Frozen contracts

Lanes code against these. Change them only through the lead.

- `firmware/components/camera/include/camera.h` and `camera/Kconfig`: the driver vtable, sizes, and model choice
- `firmware/components/board/include/board.h` and `board/Kconfig`: shared buses and pin symbols
- `firmware/components/secure_element/include/secure_element.h`: read-only SE API.
  Its Kconfig must define `SMARTBIN_SE_ENABLE` (bool) and `SMARTBIN_SE_I2C_ADDR`
  (7-bit, 0 = auto-probe).
- `docs/API.md`: HTTP endpoints, shared by the firmware, the mock, and the viewer
- `firmware/components/testpattern/frames/frame_01..10.jpg`: 320x240 test frames
  (ffmpeg `testsrc`), used by the firmware test pattern and by the mock

## Lanes

| Lane | Branch | Owns |
|---|---|---|
| L1 fw-core | `lane/fw-core` | `firmware/` project files, `main/` (except `www/`), `components/board/` (except the header and Kconfig), `components/testpattern/` (except `frames/`), `scripts/` |
| L2 arducam | `lane/arducam` | `firmware/components/arducam/`, `docs/hardware-camera.md` |
| L3 secure element | `lane/se` | `firmware/components/secure_element/` (except the header), `docs/security.md` |
| L4 viewer + mock | `lane/viewer` | `firmware/main/www/`, `tools/` |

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
- The toolchain will be `cam/idfbox.sh`, a bwrap box the owner runs. It is being
  written.
