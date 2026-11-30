# 147-smart-bin

Code for a smart recycling bin. An ESP32 on the bin notices an object dropped in the
receptacle (bottles and cans) with an ultrasonic sensor, takes a frame with an
Arducam SPI camera, classifies it as trash or recyclable on the board, and reports
the result over MQTT (TLS) to a cloud broker and a Node-RED dashboard. Streaming the
camera to a phone over WiFi is still in the code, off by default. An ATECC608A
secure element is planned for secure connections; it is not fitted yet, and the
firmware only has a read-only probe for it.

**Status (2026-11-14):** the firmware builds (PlatformIO). The owner's board booted
an earlier build on 2026-11-11 and found the camera; the classifier ran out of
memory, and the memory defaults have been cut since. The current branch
(`mqtt-bearssl`: MQTT over BearSSL, HTTP off by default) has not run on hardware
yet. See `firmware/README.md`.

| Path | What |
|---|---|
| `firmware/` | PlatformIO project (Arduino-ESP32) for the ESP32 |
| `firmware/nodered/` | Node-RED dashboard flow for the MQTT telemetry |
| `firmware/db/` | PostgreSQL schema for the MQTT messages the logger receives |
| `tinyML/` | Training of the trash/recyclable model the firmware embeds |
| `tools/` | PC-side tools, including a mock of the bin's HTTP API |
| `docs/PLAN.md` | Architecture, decisions, status |
| `docs/API.md` | Interface contract: MQTT topics and payload, HTTP API |
| `docs/QUESTIONS.md` | Open questions only the owner can answer |
| `docs/security.md` | What the firmware exposes, the secure element, options for secure links |
| `docs/hardware-camera.md` | Camera wiring, power and limits |
