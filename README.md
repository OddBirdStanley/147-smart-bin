# 147-smart-bin

Code for a smart recycling bin. An ESP32 on the bin scans the object dropped in the
receptacle (bottles and cans) with an Arducam SPI camera, and streams the view over
WiFi. An ATECC608A secure element is wired for secure connections.

**Status:** MVP in progress. The goal is to watch the stream on a phone. The
firmware builds (PlatformIO, 2026-11-07); nothing has run on hardware yet.

| Path | What |
|---|---|
| `firmware/` | PlatformIO project (Arduino-ESP32) for the ESP32 |
| `tools/` | PC-side tools, including a mock of the bin's HTTP API |
| `docs/PLAN.md` | Architecture, decisions, work lanes |
| `docs/API.md` | HTTP API contract |
| `docs/QUESTIONS.md` | Open questions only the owner can answer |
