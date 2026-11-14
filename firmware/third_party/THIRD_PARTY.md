# Third-party material in the firmware

Checked on 2026-11-04; paths updated for the PlatformIO port on 2026-11-07;
the classifier's libraries (sections 2 and 5) added on 2026-11-11; the MQTT
libraries and the course kit's headers (sections 6 and 7) listed on
2026-11-14, with their licences not yet checked. The
project itself has no licence yet (docs/QUESTIONS.md Q10). Every file
copied from upstream is in `firmware/third_party/arducam-pico-spi-cam/`,
unmodified, next to its licence text, except the course kit's headers in
`firmware/include/` (section 7). The driver (`firmware/src/arducam.cpp`)
and `firmware/third_party/ArduCAM.h` were written for this project. Nothing
of sections 2, 5 and 6 is copied into the repository: PlatformIO links it from
packages it downloads.

## 1. ArduCAM PICO_SPI_CAM (Arducam): OV2640 tables, vendored

- Source: https://github.com/ArduCAM/PICO_SPI_CAM
- Commit: `378f3c045122b99625f59ad5fcb1aed057de7e53` (2023-04-23, the head
  of the default branch when fetched on 2026-11-04)
- Licence: the repository's `LICENSE`, a 0BSD-style grant ("Permission to
  use, copy, modify, and/or distribute this software for any purpose with or
  without fee is hereby granted"). Its copyright line reads
  "Copyright (c) 2020 The6P4C", not Arducam. The files used carry no licence
  header of their own.
- **Owner approval:** Q12 in docs/QUESTIONS.md asked whether these tables
  may be used despite that copyright line. The owner answered yes on
  2026-11-04.

| File here | Upstream path | Changes |
|---|---|---|
| `arducam-pico-spi-cam/ov2640_regs.h` | `C/ArduCAM/ov2640_regs.h` (blob `806ffeab0f70`) | none (file mode 0644 as upstream) |
| `arducam-pico-spi-cam/LICENSE` | `LICENSE` (blob `c1fab9950cca`) | none |

SHA-256 of the two files as vendored, identical to upstream:
`9af74e4a3aaf53c1cf2eb301e3d1ae82d0380b446de814fe17ec59f406fa7ee7`
(`ov2640_regs.h`) and
`f8c075c91ad98099f91aca2883c00694ee1a9ea79f00265e6fce05b7cb60f844`
(`LICENSE`).

How the firmware uses them:

- `arducam.cpp` includes the header unmodified and uses seven of its
  tables: `OV2640_JPEG_INIT`, `OV2640_YUV422`, `OV2640_JPEG`, and one JPEG
  size table chosen at build time (320x240, 640x480, 800x600 or
  1600x1200). The tables are `const` with internal linkage, so the compiler
  drops the ones a build does not use. The file is not trimmed: keeping it
  byte-identical to upstream is simpler to check than a cut-down copy.
- Two things the upstream header needs are provided without touching it.
  It includes `ArduCAM.h`, which in upstream pulls in the Raspberry Pi Pico
  SDK; `firmware/third_party/ArduCAM.h` stands in and defines only
  `struct sensor_reg` (two `uint16_t`, as upstream). And one of its tables,
  `OV2640_SVGA`, is written `OV2640_SVGA[] { ... }` without `=`, which is
  C++ but not C; `arducam.cpp` is C++.
- `arducam.cpp` replays the order of writes from upstream's
  `C/ArduCAM/ArduCAM.cpp` (`InitCAM()` for the OV2640 in JPEG mode, then
  `OV2640_set_JPEG_size()`), and writes each table the way upstream's
  `wrSensorRegs8_8()` does, including the closing `{0xFF, 0xFF}` entry. The
  code is new; the sequence is taken from that file (same licence). The
  1 s settle after setting the size is from upstream's
  `Arducam_MINI_2MP_Plus_Videostreaming.cpp` example.
- One write is ours, not Arducam's: the JPEG quality (DSP register 0x44,
  QS), after the size table.

Obligations: the 0BSD-style grant asks for nothing, not even attribution.
The licence text is kept next to the file anyway.

The same tables also ship in the ArduCAM Arduino library (section 4). The
seven tables used here were compared after stripping whitespace and
comments: they are identical in both repositories.

## 2. esp32-camera (Espressif): its JPEG decoder is linked, nothing vendored

- Source: https://github.com/espressif/esp32-camera, commit
  `281d951f75b6559adec3cdb8cf076366da103880` (Apache-2.0, with one file
  under MIT from OpenMV).
- **Linked since 2026-11-11, from the Arduino core, not from this repo.**
  The classifier calls `esp_jpg_decode()` (`conversions/esp_jpg_decode.c`,
  Apache-2.0). That pulls in esp32-camera's copy of ChaN's TJpgDec
  (`tjpgd.c`, ChaN's permissive licence). Both come prebuilt in the core's
  `tools/sdk/esp32/lib/libesp32-camera.a`; the core's `versions.txt` names
  esp32-camera `master f0bb429`. The ESP32 ROM also has a TJpgDec, but this
  link uses the archive's copy (in flash, `jd_prepare` at `0x401182f8`).
- Its OV2640 tables (`ov2640_settings.h`, `ov2640_regs.h`) and the two
  licence texts were vendored until 2026-11-04 and are now removed: the
  Mini driver uses Arducam's tables instead (section 1). They are in git
  history, added in 6ef92f9.
- What remains is an idea, not code: `sccbRead()` ends the register-address
  write with a STOP before the read (STOP + START rather than a repeated
  start), as esp32-camera's `SCCB_Read()` falls back to. The QS default of
  12 is the value esp32-camera's examples use.

## 3. Arducam Mega SDK (Arducam): no longer used

- Source: https://github.com/ArduCAM/Arducam_Mega, commit
  `146e058b1b5e57bd0d2c64885d0642390e11b6b1` (MIT).
- Its constants were used only by `arducam_mega.c`, which was removed on
  2026-11-04 together with the vendored `third_party/arducam-mega/LICENSE`
  (the owner has a Mini 2MP Plus only). Both are in git history at a178ea9.
- `arducam.cpp` keeps the ArduChip framing that this SDK shares with the
  Mini (write bit 0x80, burst command 0x3C). Those are interface facts and
  no SDK code is in it.

## 4. ArduCAM Arduino library: read only, not vendored (copyleft)

- Source: https://github.com/ArduCAM/Arduino
- Commit: `066a7ea1ccae4813e9a9b9d04e55f96bb8b4039e` (2022-07-13)
- **The licence is contradictory, so we treat it as LGPL.** The repository's
  root `LICENSE` is MIT ("Copyright (c) 2015 Lee"). But the library directory
  `ArduCAM/` contains `LICENSE.txt` = LGPL-2.1, and the headers of
  `ArduCAM.cpp` and `ArduCAM.h` say LGPL-2.1-or-later. `ov2640_regs.h` (the
  OV2640 tables) has no header of its own and sits in that LGPL directory.
- Nothing from it is copied: no code, no tables, no comments. The tables we
  use come from PICO_SPI_CAM (section 1), not from here.
- It was read for the Mini 2MP Plus's ArduChip interface: the register
  addresses and bits (test register 0x00; FIFO control 0x04, where 0x01
  clears and 0x02 starts; controller reset 0x07, written 0x80 then 0x00;
  trigger 0x41 with done bit 0x08; FIFO length 0x42–0x44 with a 23-bit mask;
  burst read 0x3C; SPI mode 0). It was also read for the examples' capture
  sequence and the OV2640 SCCB address 0x30. On 2026-11-04 it was read again
  only to confirm that its `InitCAM()` and `wrSensorRegs8_8()` send the same
  sequence as PICO_SPI_CAM's, and that the seven tables are the same. We use
  these as interface facts: they are what the hardware responds to, and most
  of them also appear in the 0BSD-licensed PICO_SPI_CAM code.
  **Flagged for the owner:** this is the only place the project leans on
  reading copyleft code.

## 5. ESP_TF 2.1.1: TensorFlow Lite Micro and ESP-NN, linked, not vendored

- Source: the PlatformIO registry package `nickjgniklu/ESP_TF@2.1.1`
  (https://github.com/Nickjgniklu/ESP_TF), pinned in
  `firmware/platformio.ini` `lib_deps`. The registry archive's SHA-256 is
  `5cad65de8f3e781718d7f682f1bb6d7b8c6accb0cd7bd5f787ee2bc77f6259d4`.
  PlatformIO downloads it into `firmware/.pio/libdeps/` (git-ignored); no
  file of it is in this repository.
- What it is: the sources of Espressif's esp-tflite-micro
  (https://github.com/espressif/esp-tflite-micro), repackaged as an Arduino
  library. Its TFLM and ESP-NN sources match esp-tflite-micro's releases
  v1.2.0 to v1.3.2.
- Licences: the packaging is MIT. Its `LICENSE` adds that "licenses from
  tensorflow and espressif apply". The bundled code keeps its own headers:

  | Part | Licence | Linked into the firmware |
  |---|---|---|
  | TensorFlow Lite Micro (The TensorFlow Authors) | Apache-2.0 | yes |
  | ESP-NN (Espressif) | Apache-2.0 | yes |
  | FlatBuffers (Google) | Apache-2.0 | yes |
  | gemmlowp `fixedpoint` (The Gemmlowp Authors) | Apache-2.0 | yes (headers) |
  | ruy (Google) | Apache-2.0 | no |
  | KissFFT (Mark Borgerding) | BSD-3-Clause (`kissfft/COPYING`) | no |

- Obligations: none for building and using the firmware. Apache-2.0 asks
  that anyone who **distributes** the firmware binary also gives out a copy
  of the Apache-2.0 licence, and keeps the attribution notices. The
  package ships no NOTICE file. Flagged for the owner in case binaries are
  ever handed out.
- **Owner approval:** on 2026-11-11 the owner allowed a pinned registry
  library for TFLM. That is an exception to PLAN D10 ("no registry
  libraries").

## 6. MQTT libraries: PubSubClient and ArduinoBearSSL, linked, not vendored

- Sources: the PlatformIO registry packages `knolleary/PubSubClient@2.8`
  (MQTT) and `arduino-libraries/ArduinoBearSSL@1.8.0` (TLS, with BearSSL
  inside), pinned in `firmware/platformio.ini` `[mqtt]` and downloaded into
  `firmware/.pio/libdeps/` (git-ignored). No file of them is in this
  repository.
- ArduinoBearSSL's own dependencies (`Arduino_SecureElement@1.0.1`,
  `ArduinoECCX08@1.4.1`, `Arduino_SE05X@0.0.2`) are pinned too, but
  `lib_ignore` keeps them out of the build.
- Licences: **not checked yet**. No copy of these packages was on this
  machine when this section was written (2026-11-14), and the check needs
  their `LICENSE` files. Do it before binaries are handed out. Flagged for
  the owner with Q10.

## 7. IoT@UCI course kit headers, copied

- `firmware/include/iot_common.h`, `iot_display.h`, `iot_pins.h` and
  `iot_provision.h`: given code from the IoT@UCI course kit (Fall 2026),
  committed by the collaborator in 337fb95.
  `iot_provision.h` is used; the others are not
  (`firmware/README.md`, *Lab-kit headers*).
- Licence: none stated in the files. Whether the course allows
  redistribution in a public repository is not known; flagged for the owner
  with Q10.

## The model

`firmware/model/trash_classifier.tflite` is this project's own model,
trained in `tinyML/`. It starts from Keras' ImageNet-pretrained MobileNetV1
0.25 weights (`tinyML/README.md`), so the flashed model carries weights
derived from them. Keras publishes the applications' weights with their own
licence terms, and ImageNet has its own terms of use. Neither was checked
in this change; **flagged for the owner** together with Q10.

## Not consulted

- The Linux kernel OV2640 driver (`drivers/media/i2c/ov2640.c`, GPL-2.0).
