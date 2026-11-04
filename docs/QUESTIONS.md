# Open questions for the owner

These are things only you can answer. Until you do, the firmware uses the stated
default, and every default is a Kconfig option (`idf.py menuconfig`).

| # | Question | Default until answered |
|---|---|---|
| Q1 | ~~Which ESP32 chip and board?~~ **Answered 2026-11-04:** classic ESP32, no PSRAM. Still open: flash size (2 MB or more is needed; a DevKitC usually has 4 MB). | 2 MB flash layout (fits 2 MB and 4 MB) |
| Q2 | ~~Which Arducam module?~~ **Answered 2026-11-04:** Arducam Mini 2MP Plus (OV2640). | Mini 2MP Plus is the default model |
| Q3 | ~~Wiring?~~ **Answered 2026-11-04:** the DevKitC defaults are correct, everything at 3.3 V. Still open: external I2C pull-ups? | SCLK 18, MISO 19, MOSI 23, CS 5, SDA 21, SCL 22 |
| Q4 | ATECC608A part: blank (ATECC608A-MAHDA), Trust&Go (TNGTLS), TrustFLEX (TFLXTLS), or a module? Has anyone configured or locked it? **2026-11-04: not installed yet.** | Secure element switched off (`SMARTBIN_SE_ENABLE=n`) |
| Q5 | May we ever write or lock the ATECC608A? (Irreversible. Only needed for a blank chip.) | No |
| Q6 | WiFi: join your network, run the bin's own access point, or both? (Credentials go in a git-ignored file and are never committed.) | Both: STA if configured, AP fallback |
| Q7 | What does "secure connection" have to protect against? (Someone on the WiFi watching, a fake bin, a stranger viewing, remote access over the internet …) | See docs/security.md once written |
| Q8 | Phone OS(es) to support, and is a browser page fine, or do you want an app? | Browser page, iOS Safari + Android Chrome |
| Q9 | Target frame size / frame rate? | 320x240, as fast as it goes |
| Q10 | Project license? (Matters if we vendor Arducam register tables.) | None chosen; vendored code keeps its own notice |
| Q11 | Git remote to push to? (This machine has no push credentials.) | Local commits only |
| Q12 | The OV2640 tables Arducam tuned for the Mini 2MP Plus exist under a 0BSD-style licence (Arducam PICO_SPI_CAM), but its copyright line names someone other than Arducam. May we use them? We currently use the generic esp32-camera tables (Apache-2.0), which are untested behind the Mini's FIFO chip. | Not used |
