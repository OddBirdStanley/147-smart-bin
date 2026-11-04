# Third-party material in `components/arducam`

Checked on 2026-11-04. The project itself has no licence yet (docs/QUESTIONS.md
Q10). Every file copied from upstream is in `third_party/`, unmodified, next
to its licence text. The driver sources (`arducam_*.c`, `arducam_spi.h`)
were written for this project.

## 1. esp32-camera (Espressif): vendored

- Source: https://github.com/espressif/esp32-camera
- Commit: `281d951f75b6559adec3cdb8cf076366da103880` (2026-10-30)
- Repository licence: Apache-2.0. Upstream has no `NOTICE` file (checked).

| File here | Upstream path | Notice in the file | Changes |
|---|---|---|---|
| `third_party/esp32-camera/ov2640_settings.h` | `sensors/private_include/ov2640_settings.h` | Copyright 2015-2016 Espressif Systems (Shanghai) PTE LTD, Apache-2.0 | none |
| `third_party/esp32-camera/ov2640_regs.h` | `sensors/private_include/ov2640_regs.h` | OpenMV project, Copyright (c) 2013/2014 Ibrahim Abdelkader, MIT | none (file mode set to 0644) |
| `third_party/esp32-camera/LICENSE` | `LICENSE` | Apache-2.0 text | none |
| `third_party/esp32-camera/LICENSE-OpenMV-MIT` | (written here) | MIT text with the copyright line from `ov2640_regs.h` | new file, see its preamble |

How `arducam_mini_2mp_plus.c` uses them:

- It writes the tables `ov2640_settings_cif`, `_to_cif`, `_to_svga`,
  `_to_uxga` and `_jpeg3` as they are.
- It follows esp32-camera's init order (`reset()`, `set_pixformat()`,
  `set_framesize()`, `set_quality()` in `sensors/ov2640.c` and
  `driver/esp_camera.c`). It uses the same JPEG clock values (CLKRC 0,
  R_DVP_SP 8, or 12 at UXGA) and the same QS semantics (0..63, lower is
  better).
- `ov2640_set_framesize()` re-implements the window arithmetic of
  `set_framesize()`/`set_window()` in `sensors/ov2640.c` (MIT, OpenMV header)
  for our four 4:3 sizes. This is a re-implementation of the logic; no code
  was copied.
- `sccb_read()` falls back from repeated start to STOP + START, the same idea
  as `SCCB_Read()` in `driver/sccb-ng.c`. Only the idea is used; no code was
  copied.
- One deliberate deviation lives in our code, not in the vendored files:
  after `_jpeg3`, IMAGE_MODE is rewritten without `IMAGE_MODE_HREF_VSYNC`
  (the reason is in `ov2640_set_jpeg()`).

Obligations (Apache-2.0 §4, MIT): keep these licence texts and notices with
the files, and ship them with any binary distribution. That last point is
the owner's to handle. Caveat: `ov2640_settings.h` defines non-static arrays
(`ov2640_settings_cif`, `agc_gain_tbl`, ...). If esp32-camera itself is ever
linked into the same firmware, those symbols will clash.

## 2. Arducam Mega SDK (Arducam): constants and protocol, not vendored

- Source: https://github.com/ArduCAM/Arducam_Mega
- Commit: `146e058b1b5e57bd0d2c64885d0642390e11b6b1` (2025-06-20, SDK 3.0.0)
- Licence: MIT, "Copyright 2021 Arducam Technology co., Ltd. All Rights
  Reserved." The text is in `third_party/arducam-mega/LICENSE`, copied
  unmodified. Upstream's file has no final period and no trailing newline,
  and the copy keeps that.
- Used in `arducam_mega.c`: register addresses, bit masks, sensor IDs
  0x81–0x87, resolution codes (including the `legacyMode()` mapping), quality
  codes, the SPI framing (a dummy byte on register reads and after the burst
  command), and the order of operations, all from `src/Arducam/ArducamCamera.c`
  and `ArducamCamera.h`. The code is new; the constants are copied, and the
  MIT notice is repeated in the file header.
- `arducam_spi.c` uses framing that this SDK shares with the Mini: write bit
  0x80, burst command 0x3C.

## 3. ArduCAM Arduino library: read only, not vendored (copyleft)

- Source: https://github.com/ArduCAM/Arduino
- Commit: `066a7ea1ccae4813e9a9b9d04e55f96bb8b4039e` (2022-07-13)
- **The licence is contradictory, so we treat it as LGPL.** The repository's
  root `LICENSE` is MIT ("Copyright (c) 2015 Lee"). But the library directory
  `ArduCAM/` contains `LICENSE.txt` = LGPL-2.1, and the headers of
  `ArduCAM.cpp` and `ArduCAM.h` say LGPL-2.1-or-later. `ov2640_regs.h` (the
  OV2640 tables) has no header of its own and sits in that LGPL directory.
- Nothing from it is copied: no code, no tables, no comments.
- It was read for the Mini 2MP Plus's ArduChip interface: the register
  addresses and bits (test register 0x00; FIFO control 0x04, where 0x01
  clears and 0x02 starts; controller reset 0x07, written 0x80 then 0x00;
  trigger 0x41 with done bit 0x08; FIFO length 0x42–0x44 with a 23-bit mask;
  burst read 0x3C; SPI mode 0). It was also read for the examples' capture
  sequence, the OV2640 SCCB address 0x30, the chip ID 0x26 at 0x0A, and the
  fact that ArduCAM's JPEG setup writes IMAGE_MODE = 0x10. We use these as
  interface facts: they are what the hardware responds to, and several of
  them also appear in the MIT Mega SDK. **Flagged for the owner:** this is
  the only place the project leans on reading copyleft code.
- **Gap:** ArduCAM's own OV2640 tables are the ones tuned for this module and
  its FIFO, and they are not used. The OV2640 setup is esp32-camera's
  instead, which is proven only with the sensor wired straight to an ESP32,
  not behind an ArduChip. If frames from the Mini are bad, this gap is the
  first thing to look at (docs/hardware-camera.md).

## 4. ArduCAM PICO_SPI_CAM: not used, a possible way to close the gap

- Source: https://github.com/ArduCAM/PICO_SPI_CAM
- Commit: `378f3c045122b99625f59ad5fcb1aed057de7e53` (2023-04-23)
- Its `LICENSE` is 0BSD-style ("Permission to use, copy, modify, and/or
  distribute this software for any purpose with or without fee is hereby
  granted"), but the copyright line reads "Copyright (c) 2020 The6P4C", not
  Arducam. `C/ArduCAM/ov2640_regs.h` holds the same ArduCAM OV2640 tables,
  with no LGPL header.
- It is Arducam's own repository, so this may be a valid permissive grant of
  those tables, but the odd copyright line makes it unclear. Whether to use
  it is the owner's call; nothing here depends on it.

## Not consulted

- The Linux kernel OV2640 driver (`drivers/media/i2c/ov2640.c`, GPL-2.0).
