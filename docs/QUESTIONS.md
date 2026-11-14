# Open questions for the owner

These are things only you can answer. Until you do, the firmware uses the stated
default. Most defaults are build options in `firmware/include/config.h`; the
others are simply what the code does today.

| # | Question | Default until answered |
|---|---|---|
| Q1 | ~~Which ESP32 chip and board?~~ **Answered 2026-11-04:** classic ESP32, no PSRAM, 4 MB flash, 320 KB RAM (the classic ESP32's DRAM figure, by our reading). | 4 MB flash layout |
| Q2 | ~~Which Arducam module?~~ **Answered 2026-11-04:** Arducam Mini 2MP Plus (OV2640). | Mini 2MP Plus is the default model |
| Q3 | ~~Wiring?~~ **Answered 2026-11-04:** the DevKitC defaults are correct, everything at 3.3 V. Still open: external I2C pull-ups? (The ultrasonic sensor and LED came later and are not covered by this answer: Q13.) | SCLK 18, MISO 19, MOSI 23, CS 5, SDA 21, SCL 22 |
| Q4 | ATECC608A part: blank (ATECC608A-MAHDA), Trust&Go (TNGTLS), TrustFLEX (TFLXTLS), or a module? Has anyone configured or locked it? **2026-11-04: not installed yet.** | Secure element switched off (`SMARTBIN_SE_ENABLE=0`; env `camera-se` turns it on) |
| Q5 | May we ever write or lock the ATECC608A? (Irreversible. Only needed for a blank chip.) | No |
| Q6 | WiFi: join your network, run the bin's own access point, or both? (Since 337fb95 the hotspot credentials are typed over Serial and kept in NVS, never committed.) | Both: STA with the stored credentials, an open AP when the join fails (with HTTP off, nothing but mDNS answers on it) |
| Q7 | What does "secure connection" have to protect against? (Someone on the WiFi watching, a fake bin, a stranger viewing, remote access over the internet, a fake broker, someone reading the credentials out of the board's flash …) | docs/security.md: its threat list (§7) and what the firmware exposes today; MQTT is encrypted but the broker is not verified, and the stored credentials are not encrypted |
| Q8 | Phone OS(es) to support, and is a browser page fine, or do you want an app? | Browser page, iOS Safari + Android Chrome, in HTTP builds only; the default build has the Node-RED dashboard instead (Q17) |
| Q9 | Target frame size / frame rate? | 320x240, as fast as it goes |
| Q10 | Project license? (Matters if we vendor Arducam register tables.) | None chosen; vendored code keeps its own notice |
| Q11 | ~~Git remote to push to?~~ **Answered 2026-11-04:** the owner added the GitHub remote `OddBirdStanley/147-smart-bin` and pushed `master`. (This machine still has no push credentials.) | The owner pushes |
| Q12 | ~~May we use the OV2640 tables Arducam tuned for the Mini 2MP Plus (Arducam PICO_SPI_CAM, 0BSD-style licence whose copyright line names someone other than Arducam)?~~ **Answered 2026-11-04: yes.** They replace the generic esp32-camera tables. | Arducam tables used |
| Q13 | The ultrasonic sensor and the LED (added in fec3c49): which sensor model, powered from 5 V or 3.3 V, and if 5 V, does its echo (GPIO 27) go through a divider to 3.3 V? ESP32 GPIOs are not 5 V tolerant. Which LED on GPIO 25: an indicator, or light for the camera, and with what resistor or driver? | Trigger 26, echo 27, LED 25 (high = on), detection within 15 cm (`config.h`); voltage unknown, nothing assumed |
| Q14 | Who owns the EMQX Cloud deployment and issues its MQTT users? Do the bin and Node-RED share one login or have one each, and who holds them? | The deployment named in `firmware/nodered/flows.json`; logins are entered by hand (Serial `PROVISION` on the bin, the broker node in Node-RED) and are not in the repository |
| Q15 | Does the course require a particular TLS setup, for example `WiFiClientSecure`, or verifying the broker's CA ("Lab 6", as the code comments say)? The firmware uses ArduinoBearSSL (PLAN D12), not `WiFiClientSecure`, and does not verify the broker by default. | BearSSL; `SMARTBIN_MQTT_TLS_VERIFY=0` (1 verifies against the library's roots plus `include/mqtt_ca.h`) |
| Q16 | What should the bin do with a classification: sort the item, signal it, count it? Today it only turns the LED off and publishes the result. | Nothing beyond the LED and the MQTT message; `POST /api/event` stays reserved (API.md) |
| Q17 | Is the phone viewer (HTTP stream and page) still wanted? Without PSRAM it does not fit next to the classifier by arithmetic (`firmware/README.md`, *Classifier* → *Memory*). | Off (`SMARTBIN_HTTP_ENABLE=0`); the code stays and builds |
| Q18 | What should a bin with no stored credentials do at boot? Today `setup()` waits at the Serial prompts with no timeout, so such a bin needs a laptop to start. | Wait for Serial input, as the code does |
