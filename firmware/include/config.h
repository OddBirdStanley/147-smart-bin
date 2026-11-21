/*
 * config.h - every build option of the smartbin firmware, with its default.
 *
 * Override any option with -D in platformio.ini build_flags, for example
 * -DSMARTBIN_FRAME_WIDTH=640. WiFi credentials go in include/secrets.h
 * (git-ignored; copy secrets.example.h). Without that file the bin runs its
 * own access point only.
 */
#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef SMARTBIN_FW_VERSION
#define SMARTBIN_FW_VERSION "0.2.0"
#endif

/* ---- Network --------------------------------------------------------- */

/* DHCP and mDNS name (http://<hostname>.local/). Letters, digits, '-'; 1-32. */
#ifndef SMARTBIN_HOSTNAME
#define SMARTBIN_HOSTNAME "smartbin"
#endif

/* The network to join. An empty SSID means access point only. With a
 * password, only WPA2 or newer networks are accepted (Arduino-ESP32's
 * default minimum). */
#ifndef SMARTBIN_WIFI_STA_SSID
#define SMARTBIN_WIFI_STA_SSID ""
#endif
#ifndef SMARTBIN_WIFI_STA_PASSWORD
#define SMARTBIN_WIFI_STA_PASSWORD ""
#endif
/* Seconds to try joining before falling back to the access point. */
#ifndef SMARTBIN_WIFI_STA_TIMEOUT_S
#define SMARTBIN_WIFI_STA_TIMEOUT_S 15
#endif

/* The bin's own access point. With APPEND_MAC, the last two bytes of the AP
 * MAC are appended (smartbin-A1B2), so two bins never share an SSID. */
#ifndef SMARTBIN_WIFI_AP_SSID
#define SMARTBIN_WIFI_AP_SSID "smartbin-"
#endif
#ifndef SMARTBIN_WIFI_AP_APPEND_MAC
#define SMARTBIN_WIFI_AP_APPEND_MAC 1
#endif
/* 8-63 characters for WPA2. Empty starts an OPEN access point that anyone in
 * range can join and watch the camera on; the log warns loudly. Any other
 * length fails the build. */
#ifndef SMARTBIN_WIFI_AP_PASSWORD
#define SMARTBIN_WIFI_AP_PASSWORD ""
#endif
#ifndef SMARTBIN_WIFI_AP_CHANNEL
#define SMARTBIN_WIFI_AP_CHANNEL 6
#endif
/* Phones connected to the access point at once. */
#ifndef SMARTBIN_WIFI_AP_MAX_STA
#define SMARTBIN_WIFI_AP_MAX_STA 4
#endif

/* ---- Cloud (MQTT over TLS, src/main.cpp) ---------------------------- */

/* 0 (default): the TLS connection to the broker is encrypted but the broker
 * is NOT verified. Any server that answers on the broker's name (a spoofed
 * DNS answer, a hostile hotspot) can pose as the broker and read the MQTT
 * username, password and telemetry. Same behaviour as the lab's
 * setInsecure() before; kept so the first hardware test measures memory
 * only. 1: the broker's certificate chain must end at a trust anchor
 * (ArduinoBearSSL's built-in roots, plus include/mqtt_ca.h if it exists),
 * be in date, and name the broker host; no connection is tried until SNTP
 * has set the clock. firmware/README.md "Cloud (MQTT over TLS)". */
#ifndef SMARTBIN_MQTT_TLS_VERIFY
#define SMARTBIN_MQTT_TLS_VERIFY 1
#endif
/* SNTP servers, started once WiFi is up. The clock matters only with
 * SMARTBIN_MQTT_TLS_VERIFY=1 (certificate dates). */
#ifndef SMARTBIN_NTP_SERVER_1
#define SMARTBIN_NTP_SERVER_1 "pool.ntp.org"
#endif
#ifndef SMARTBIN_NTP_SERVER_2
#define SMARTBIN_NTP_SERVER_2 "time.nist.gov"
#endif

/* ---- Stream ---------------------------------------------------------- */

/* 1 starts the HTTP server (docs/API.md: viewer, /stream, /capture,
 * /api/status, /api/classify) and answers it from loop(). 0 (default since
 * 2026-11-13) leaves it off to save heap for the classifier and MQTT; the
 * code is still compiled. */
#ifndef SMARTBIN_HTTP_ENABLE
#define SMARTBIN_HTTP_ENABLE 0
#endif

/* Concurrent /stream viewers, 1-8. Each one costs a 4 KiB task stack plus up
 * to about 10-15 KB of TCP and WiFi buffers while a frame is in flight (an
 * estimate). Over the cap: 503 with Retry-After: 2. 1 by default since
 * 2026-11-11: on the owner's board the classifier only fits with one (its
 * heap reserve grows by 16 KiB per viewer; firmware/README.md "Classifier"). */
#ifndef SMARTBIN_STREAM_MAX_CLIENTS
#define SMARTBIN_STREAM_MAX_CLIENTS 1
#endif
/* Seconds a viewer may take to receive one frame before it is dropped. The
 * viewers share the two frame buffers, so a stalled viewer can pause capture
 * for at most this long. */
#ifndef SMARTBIN_SEND_TIMEOUT_S
#define SMARTBIN_SEND_TIMEOUT_S 5
#endif

/* ---- Wiring (classic ESP32 DevKitC defaults, confirmed 2026-11-04) ---- */

#ifndef SMARTBIN_PIN_SPI_SCLK
#define SMARTBIN_PIN_SPI_SCLK 18
#endif
#ifndef SMARTBIN_PIN_SPI_MISO
#define SMARTBIN_PIN_SPI_MISO 19
#endif
#ifndef SMARTBIN_PIN_SPI_MOSI
#define SMARTBIN_PIN_SPI_MOSI 23
#endif
#ifndef SMARTBIN_PIN_CAM_CS
#define SMARTBIN_PIN_CAM_CS 5
#endif
/* The I2C bus carries the camera's SCCB and the ATECC608A. Arduino-ESP32
 * always turns the internal pull-ups on; they are weak, so external 4.7k
 * pull-ups are better. */
#ifndef SMARTBIN_PIN_I2C_SDA
#define SMARTBIN_PIN_I2C_SDA 21
#endif
#ifndef SMARTBIN_PIN_I2C_SCL
#define SMARTBIN_PIN_I2C_SCL 22
#endif
/* The Mini's maximum SPI clock is not confirmed; stay at 8 MHz until frames
 * work. */
#ifndef SMARTBIN_SPI_CLOCK_HZ
#define SMARTBIN_SPI_CLOCK_HZ 8000000
#endif
#ifndef SMARTBIN_I2C_FREQ_HZ
#define SMARTBIN_I2C_FREQ_HZ 100000
#endif

/* ---- Camera ---------------------------------------------------------- */

/* 1 serves the ten embedded test frames instead of the camera (env
 * testpattern, which also embeds the frames). */
#ifndef SMARTBIN_TESTPATTERN
#define SMARTBIN_TESTPATTERN 0
#endif
/* 320, 640, 800 or 1600; the height is 3/4 of it. The test pattern is always
 * 320x240. Without PSRAM only 320 and 640 are practical. */
#ifndef SMARTBIN_FRAME_WIDTH
#define SMARTBIN_FRAME_WIDTH 320
#endif
#define SMARTBIN_FRAME_HEIGHT (SMARTBIN_FRAME_WIDTH * 3 / 4)
/* OV2640 JPEG quantiser scale (QS register), 0-63: lower is better and
 * bigger. 12 is esp32-camera's example default; about 8 for high and 25 for
 * low quality are starting points, not measured. */
#ifndef SMARTBIN_JPEG_QUALITY
#define SMARTBIN_JPEG_QUALITY 12
#endif
/* Bytes per JPEG frame buffer, a multiple of 4. Two are allocated at boot,
 * before WiFi; a frame that does not fit is dropped (camera.dropped) and
 * logged as "camera: FRAME TOO BIG". At 320x240 and quality 12 the 57
 * frames saved from the owner's camera (tinyML/dataset) are 3.4-8.0 KB.
 * With HTTP off only the classifier reads frames, and 12 KiB leaves 1.5
 * times the largest, which gives the classifier 8 KiB more heap. With HTTP
 * on, 16 KiB leaves twice the largest, because a viewer sees every dropped
 * frame. The other sizes are estimates (esp32-camera sizes a JPEG buffer at
 * width x height / 5). */
#ifndef SMARTBIN_FRAME_BUF_SIZE
#if SMARTBIN_FRAME_WIDTH <= 320 && !SMARTBIN_HTTP_ENABLE
#define SMARTBIN_FRAME_BUF_SIZE 12288
#elif SMARTBIN_FRAME_WIDTH <= 320
#define SMARTBIN_FRAME_BUF_SIZE 16384
#elif SMARTBIN_FRAME_WIDTH <= 640
#define SMARTBIN_FRAME_BUF_SIZE 49152
#else
#define SMARTBIN_FRAME_BUF_SIZE 65536
#endif
#endif
/* How long one capture waits for the frame-done flag. An estimate with
 * headroom: large sizes and dark scenes (long exposure) take longer. */
#ifndef SMARTBIN_CAPTURE_TIMEOUT_MS
#define SMARTBIN_CAPTURE_TIMEOUT_MS 2000
#endif

/* ---- Classifier (POST /api/classify) --------------------------------- */

/* 1 builds the trash/recyclable model (model/, see update_model.py) and
 * TensorFlow Lite Micro with ESP-NN, from the ESP_TF library in
 * platformio.ini lib_deps. At the end of boot it takes 115,848 bytes of
 * heap (104,448 of tensor arena, 11,400 of resize rows; README
 * "Classifier"), and the build grows by about 3.7 KB of static RAM and
 * 0.4 MB of flash, 0.3 MB of which is the model. 0 leaves all of it out:
 * /api/classify answers 404 and /api/status says "classifier":
 * {"enabled": false}. With 0, also drop the library from lib_deps, as env
 * camera-noml does; otherwise PlatformIO still compiles it (but links
 * none of it). */
#ifndef SMARTBIN_CLASSIFIER_ENABLE
#define SMARTBIN_CLASSIFIER_ENABLE 1
#endif
/* Bytes of internal heap that must stay free once the classifier has taken
 * its memory; with less, it frees everything and reports ESP_ERR_NO_MEM.
 * The reserve is for what still allocates after setup():
 * - HTTP on: (1 + SMARTBIN_STREAM_MAX_CLIENTS) x 16 KiB, as before: each
 *   viewer's 4 KiB task and its TCP and WiFi buffers, plus as much again
 *   for the other requests and MQTT.
 * - HTTP off: 20 KiB for the MQTT connection, WiFi and the rest. This is an
 *   estimate from the core's sdkconfig and the library sources, not a
 *   measurement. The TLS handshake is the peak: about 7 KB for the server's
 *   flight waiting in WiFi RX buffers (lwIP's 5,760-byte receive window is
 *   4 full segments of 1,436 bytes, each held in a dynamic RX buffer of about
 *   1.7 KB), 1,436 bytes for WiFiClient's receive buffer, about 3 KB for
 *   2 unacknowledged send segments (TCP_OVERSIZE_MSS allocates a whole MSS
 *   per segment), and about 0.5 KB for the socket. That is about 12 KB.
 *   Other traffic (ARP, DHCP renewals, DNS, SNTP, mDNS replies) and short
 *   String and event allocations add about 4 KB. The last 4 KB allow for
 *   fragmentation. BearSSL's buffers are static and PubSubClient's 512-byte
 *   buffer is allocated before the classifier, so neither counts here. */
#ifndef SMARTBIN_CLASSIFIER_HEAP_RESERVE
#if SMARTBIN_HTTP_ENABLE
#define SMARTBIN_CLASSIFIER_HEAP_RESERVE ((1 + SMARTBIN_STREAM_MAX_CLIENTS) * 16 * 1024)
#else
#define SMARTBIN_CLASSIFIER_HEAP_RESERVE (20 * 1024)
#endif
#endif

/* ---- Secure element (ATECC608A) ------------------------------------- */

/* 1 builds the read-only probe (env camera-se). Off by default: the chip is
 * not fitted yet. When off, none of its code is compiled. */
#ifndef SMARTBIN_SE_ENABLE
#define SMARTBIN_SE_ENABLE 1
#endif
/* 7-bit address, or 0 to probe the factory defaults 0x35 (Trust&GO), 0x36
 * (TrustFLEX), 0x60 (blank) and 0x38 (TrustMANAGER); see docs/security.md. */
#ifndef SMARTBIN_SE_I2C_ADDR
#define SMARTBIN_SE_I2C_ADDR 0x60
#endif

/* ---- Ultrasonic sensor and LED ---- */

#ifndef SMARTBIN_PIN_US_TRIG
#define SMARTBIN_PIN_US_TRIG 14
#endif

#ifndef SMARTBIN_PIN_US_ECHO
#define SMARTBIN_PIN_US_ECHO 12
#endif

#ifndef SMARTBIN_PIN_LED
#define SMARTBIN_PIN_LED 25
#endif

// Item detection threshold in centimeters
#ifndef SMARTBIN_DETECT_DISTANCE_CM
#define SMARTBIN_DETECT_DISTANCE_CM 12
#endif

/* ---- Servo motor ---------------------------------------------------- */

#ifndef SMARTBIN_SERVO_ENABLE
#define SMARTBIN_SERVO_ENABLE 1
#endif

#ifndef SMARTBIN_PIN_SERVO
#define SMARTBIN_PIN_SERVO 26
#endif

#ifndef SMARTBIN_SERVO_CENTER
#define SMARTBIN_SERVO_CENTER 110
#endif

#ifndef SMARTBIN_SERVO_LEFT
#define SMARTBIN_SERVO_LEFT 50
#endif

#ifndef SMARTBIN_SERVO_RIGHT
#define SMARTBIN_SERVO_RIGHT 140
#endif

#ifndef SMARTBIN_SERVO_HOLD_MS
#define SMARTBIN_SERVO_HOLD_MS 1000
#endif