# Open questions for the owner

These are things only you can answer. Until you do, the firmware uses the stated
default, and every default is a Kconfig option (`idf.py menuconfig`).

| # | Question | Default until answered |
|---|---|---|
| Q1 | Which ESP32 chip and board? (ESP32 / S3 / C3 …, DevKitC / custom, PSRAM yes/no) | Classic ESP32, no PSRAM assumed |
| Q2 | Which Arducam module exactly? (Mini 2MP Plus OV2640, Mini 5MP Plus OV5642, Mega 3MP, Mega 5MP, other) | Both Mini 2MP Plus and Mega drivers built; test pattern selected |
| Q3 | Wiring: which GPIOs go to SPI SCLK/MISO/MOSI/CS and I2C SDA/SCL? Is the ATECC608A on the same I2C bus as the camera? Are there external pull-ups? Is everything at 3.3 V? | DevKitC pins: SCLK 18, MISO 19, MOSI 23, CS 5, SDA 21, SCL 22, one shared I2C bus |
| Q4 | ATECC608A part: blank (ATECC608A-MAHDA), Trust&Go (TNGTLS), TrustFLEX (TFLXTLS), or a module (e.g. ESP32-WROOM-32SE)? Has anyone configured or locked it? | Probe only (read-only) |
| Q5 | May we ever write or lock the ATECC608A? (Irreversible. Only needed for a blank chip.) | No |
| Q6 | WiFi: join your network, run the bin's own access point, or both? (Credentials go in a git-ignored file and are never committed.) | Both: STA if configured, AP fallback |
| Q7 | What does "secure connection" have to protect against? (Someone on the WiFi watching, a fake bin, a stranger viewing, remote access over the internet …) | See docs/security.md once written |
| Q8 | Phone OS(es) to support, and is a browser page fine, or do you want an app? | Browser page, iOS Safari + Android Chrome |
| Q9 | Target frame size / frame rate? | 320x240, as fast as it goes |
| Q10 | Project license? (Matters if we vendor Arducam register tables.) | None chosen; vendored code keeps its own notice |
| Q11 | Git remote to push to? (This machine has no push credentials.) | Local commits only |
| Q12 | The OV2640 tables Arducam tuned for the Mini 2MP Plus exist under a 0BSD-style licence (Arducam PICO_SPI_CAM), but its copyright line names someone other than Arducam. May we use them? We currently use the generic esp32-camera tables (Apache-2.0), which are untested behind the Mini's FIFO chip. | Not used |
