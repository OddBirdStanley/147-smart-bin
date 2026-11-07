# Open questions for the owner

These are things only you can answer. Until you do, the firmware uses the stated
default, and every default is a build option in `firmware/include/config.h`.

| # | Question | Default until answered |
|---|---|---|
| Q1 | ~~Which ESP32 chip and board?~~ **Answered 2026-11-04:** classic ESP32, no PSRAM, 4 MB flash, 320 KB RAM (the classic ESP32's DRAM figure, by our reading). | 4 MB flash layout |
| Q2 | ~~Which Arducam module?~~ **Answered 2026-11-04:** Arducam Mini 2MP Plus (OV2640). | Mini 2MP Plus is the default model |
| Q3 | ~~Wiring?~~ **Answered 2026-11-04:** the DevKitC defaults are correct, everything at 3.3 V. Still open: external I2C pull-ups? | SCLK 18, MISO 19, MOSI 23, CS 5, SDA 21, SCL 22 |
| Q4 | ATECC608A part: blank (ATECC608A-MAHDA), Trust&Go (TNGTLS), TrustFLEX (TFLXTLS), or a module? Has anyone configured or locked it? **2026-11-04: not installed yet.** | Secure element switched off (`SMARTBIN_SE_ENABLE=0`; env `camera-se` turns it on) |
| Q5 | May we ever write or lock the ATECC608A? (Irreversible. Only needed for a blank chip.) | No |
| Q6 | WiFi: join your network, run the bin's own access point, or both? (Credentials go in a git-ignored file and are never committed.) | Both: STA if configured, AP fallback |
| Q7 | What does "secure connection" have to protect against? (Someone on the WiFi watching, a fake bin, a stranger viewing, remote access over the internet …) | See docs/security.md once written |
| Q8 | Phone OS(es) to support, and is a browser page fine, or do you want an app? | Browser page, iOS Safari + Android Chrome |
| Q9 | Target frame size / frame rate? | 320x240, as fast as it goes |
| Q10 | Project license? (Matters if we vendor Arducam register tables.) | None chosen; vendored code keeps its own notice |
| Q11 | ~~Git remote to push to?~~ **Answered 2026-11-04:** the owner added the GitHub remote `OddBirdStanley/147-smart-bin` and pushed `master`. (This machine still has no push credentials.) | The owner pushes |
| Q12 | ~~May we use the OV2640 tables Arducam tuned for the Mini 2MP Plus (Arducam PICO_SPI_CAM, 0BSD-style licence whose copyright line names someone other than Arducam)?~~ **Answered 2026-11-04: yes.** They replace the generic esp32-camera tables. | Arducam tables used |
