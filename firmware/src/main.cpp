/*
 * main.cpp - boot order, WiFi and mDNS; the rest is in frames, http and se.
 *
 * setup(): buses, the optional secure-element probe, the frame buffers (while
 * the heap is still in one piece), WiFi, mDNS, HTTP, then the classifier
 * with what memory is left. loop() answers HTTP requests and keeps the STA
 * link up.
 */
#include <Arduino.h>
#include <ESPmDNS.h>
#include <SPI.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_timer.h>

#include "classifier.h"
#include "config.h"
#include "frames.h"
#include "http.h"
#include "se.h"
#include "led.h"
#include "ultrasonic.h"

/* sizeof includes the NUL. Arduino-ESP32 keeps the hostname in 32 bytes and
 * reads the AP SSID back as a C string from a 32-byte field, so both stop at
 * 31 characters. */
static_assert(sizeof(SMARTBIN_HOSTNAME) >= 2 && sizeof(SMARTBIN_HOSTNAME) <= 32,
              "SMARTBIN_HOSTNAME must be 1-31 characters");
static_assert(sizeof(SMARTBIN_WIFI_STA_SSID) <= 33, "SMARTBIN_WIFI_STA_SSID is longer than 32 bytes");
static_assert(sizeof(SMARTBIN_WIFI_STA_PASSWORD) <= 65,
              "SMARTBIN_WIFI_STA_PASSWORD is longer than 64 characters");
static_assert(sizeof(SMARTBIN_WIFI_AP_PASSWORD) == 1 ||
                  (sizeof(SMARTBIN_WIFI_AP_PASSWORD) >= 9 && sizeof(SMARTBIN_WIFI_AP_PASSWORD) <= 64),
              "SMARTBIN_WIFI_AP_PASSWORD must be empty (open AP) or 8-63 characters (WPA2)");
static_assert(sizeof(SMARTBIN_WIFI_AP_SSID) >= 2 &&
                  sizeof(SMARTBIN_WIFI_AP_SSID) - 1 + (SMARTBIN_WIFI_AP_APPEND_MAC ? 4 : 0) <= 31,
              "SMARTBIN_WIFI_AP_SSID (plus the 4-digit MAC suffix) must be 1-31 bytes");

namespace {

constexpr uint32_t kReconnectMs = 10000;
uint32_t s_lastReconnect;

void logHeap(const char *when)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    Serial.printf("heap %s: %u bytes free, largest block %u, lowest so far %u (internal RAM)\n", when,
                  (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
                  (unsigned)heap_caps_get_minimum_free_size(caps));
}

/* Arduino's auto-reconnect gives up after some disconnect reasons (no AP
 * found, a failed handshake), so a router that is down for a while would
 * otherwise never be rejoined. Retry every 10 s in STA mode. */
void wifiKeepAlive()
{
    if (WiFi.getMode() != WIFI_MODE_STA || WiFi.isConnected() || millis() - s_lastReconnect < kReconnectMs) {
        return;
    }
    s_lastReconnect = millis();
    WiFi.reconnect();
}

bool joinNetwork()
{
    if (SMARTBIN_WIFI_STA_SSID[0] == '\0') {
        Serial.println("wifi: no STA SSID configured (include/secrets.h); access point only");
        return false;
    }
    WiFi.mode(WIFI_STA);
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); /* then join the strongest AP with that SSID */
    Serial.printf("wifi: joining \"%s\" (timeout %d s)\n", SMARTBIN_WIFI_STA_SSID, SMARTBIN_WIFI_STA_TIMEOUT_S);
    WiFi.begin(SMARTBIN_WIFI_STA_SSID, SMARTBIN_WIFI_STA_PASSWORD);
    s_lastReconnect = millis();
    const uint32_t start = millis();
    while (millis() - start < SMARTBIN_WIFI_STA_TIMEOUT_S * 1000UL) {
        if (WiFi.isConnected()) {
            Serial.printf("wifi: joined \"%s\", IP %s\n", SMARTBIN_WIFI_STA_SSID,
                          WiFi.localIP().toString().c_str());
            return true;
        }
        wifiKeepAlive();
        delay(100);
    }
    Serial.printf("wifi: could not join \"%s\" within %d s; starting the bin's own access point\n",
                  SMARTBIN_WIFI_STA_SSID, SMARTBIN_WIFI_STA_TIMEOUT_S);
    WiFi.disconnect(true);
    return false;
}

/* Until the next reboot; a bin that fell back to AP does not retry STA. */
void startAccessPoint()
{
    char ssid[33];
#if SMARTBIN_WIFI_AP_APPEND_MAC
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(ssid, sizeof(ssid), "%s%02X%02X", SMARTBIN_WIFI_AP_SSID, mac[4], mac[5]);
#else
    snprintf(ssid, sizeof(ssid), "%s", SMARTBIN_WIFI_AP_SSID);
#endif
    const bool open = SMARTBIN_WIFI_AP_PASSWORD[0] == '\0';
    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP(ssid, open ? nullptr : SMARTBIN_WIFI_AP_PASSWORD, SMARTBIN_WIFI_AP_CHANNEL, 0,
                     SMARTBIN_WIFI_AP_MAX_STA)) {
        Serial.println("wifi: the access point did not start; restarting in 5 s");
        delay(5000);
        ESP.restart();
    }
    Serial.printf("wifi: access point \"%s\" up on channel %d, IP %s\n", ssid, SMARTBIN_WIFI_AP_CHANNEL,
                  WiFi.softAPIP().toString().c_str());
    if (open) {
        Serial.println("**************************************************************");
        Serial.printf("* The access point \"%s\" is OPEN (no password).\n", ssid);
        Serial.println("* Anyone in range can join it and watch the camera.");
        Serial.println("* Set SMARTBIN_WIFI_AP_PASSWORD in include/secrets.h.");
        Serial.println("**************************************************************");
    }
}

/* The core's mDNS (ESP-IDF 4.4) has STA and AP as predefined interfaces
 * (mdns.h), so the name should answer in either mode; not checked on
 * hardware. */
void startMdns()
{
    if (!MDNS.begin(SMARTBIN_HOSTNAME)) {
        Serial.println("mdns: failed to start; use the IP address instead");
        return;
    }
    MDNS.setInstanceName("Smart bin");
    MDNS.addService("http", "tcp", 80);
    MDNS.addServiceTxt("http", "tcp", "path", "/");
    MDNS.addServiceTxt("http", "tcp", "stream", "/stream");
    Serial.printf("mdns: advertising %s.local, _http._tcp port 80\n", SMARTBIN_HOSTNAME);
}

/* State machine for detecting an item by ultrasonic sensor and doesn't repeatedly classify the same item */ 
enum BinState {
    WAITING_FOR_ITEM,
    PROCESSING_ITEM,
    WAITING_FOR_REMOVAL
};

BinState s_binState = WAITING_FOR_ITEM;

constexpr uint32_t kSensorIntervalMs = 100;
constexpr uint32_t kLedSettleMs = 300;
constexpr uint32_t kRemovalIntervalMs = 300;

uint32_t s_lastSensorCheck = 0;
uint32_t s_stateStart = 0;
uint32_t s_lastRemovalCheck = 0;

int s_detectionCount = 0;

// Detecting the same item 2 times to prevent false trigger by debouncing technique
constexpr int kRequiredDetections = 2;

void updateSmartBin()
{
    uint32_t now = millis();

    switch (s_binState)
    {
        case WAITING_FOR_ITEM:
        {
            if (now - s_lastSensorCheck < kSensorIntervalMs) {
                break;
            }

            s_lastSensorCheck = now;

            if (ultrasonicItemDetected()) {
                s_detectionCount++;

                Serial.printf(
                    "ultrasonic: object detected (%d/%d)\n",
                    s_detectionCount,
                    kRequiredDetections
                );
            }
            else {
                s_detectionCount = 0;
            }

            if (s_detectionCount >= kRequiredDetections) {

                Serial.println("bin: item detected!");

                ledOn();

                s_stateStart = now;
                s_detectionCount = 0;

                s_binState = PROCESSING_ITEM;
            }

            break;
        }

        // If an item is detected:
        //    - Turn LED on.
        //    - Request an image capture.
        //    - Run classification.
        case PROCESSING_ITEM:
        {
            if (now - s_stateStart < kLedSettleMs) {
                break;
            }

            Serial.println("camera: classifying item...");

#if SMARTBIN_CLASSIFIER_ENABLE

            ClassifyResult result = {};

            ClassifyError error = classify(
                esp_timer_get_time(),
                result
            );

            if (error == ClassifyError::None) {

                Serial.printf(
                    "RESULT: %s (probability: %.2f)\n",
                    result.trash ? "TRASH" : "RECYCLABLE",
                    result.trash_probability
                );
            }
            else {
                Serial.printf(
                    "classifier: failed with error %d\n",
                    (int)error
                );
            }

#else
            Serial.println("classifier: disabled");
#endif

            ledOff();

            Serial.println("bin: processing complete; waiting for removal");

            s_lastRemovalCheck = 0;
            s_binState = WAITING_FOR_REMOVAL;

            break;
        }

        // After processing:
        //    - Turn LED off.
        //    - Wait until the item is removed.
        case WAITING_FOR_REMOVAL:
        {
            if (now - s_lastRemovalCheck < kRemovalIntervalMs) {
                break;
            }

            s_lastRemovalCheck = now;

            if (!ultrasonicItemDetected()) {

                Serial.println("bin: item removed; ready");

                s_binState = WAITING_FOR_ITEM;
                s_detectionCount = 0;
            }

            break;
        }
    }
}

} // namespace

void setup()
{
    Serial.begin(115200);
    Serial.printf("\nsmartbin %s (Arduino-ESP32 on ESP-IDF %s, %s)\n", SMARTBIN_FW_VERSION, esp_get_idf_version(),
                  ESP.getChipModel());
    logHeap("at boot");

    // Initialize LED and Ultrasonic sensor
    ledInit();
    ultrasonicStart();

    /* Hold the camera's CS high before the SPI pins come alive. */
    pinMode(SMARTBIN_PIN_CAM_CS, OUTPUT);
    digitalWrite(SMARTBIN_PIN_CAM_CS, HIGH);
    SPI.begin(SMARTBIN_PIN_SPI_SCLK, SMARTBIN_PIN_SPI_MISO, SMARTBIN_PIN_SPI_MOSI, -1);
    Wire.begin(SMARTBIN_PIN_I2C_SDA, SMARTBIN_PIN_I2C_SCL, SMARTBIN_I2C_FREQ_HZ);

#if SMARTBIN_SE_ENABLE
    seProbe(); /* before the capture task starts using the I2C bus */
#else
    Serial.println("se: secure element support not built in");
#endif

    if (!framesStart()) {
        Serial.println("frames: no memory for the frame buffers; the camera stays off");
    }
    logHeap("after the frame buffers");

    WiFi.persistent(false); /* settings come from config.h only; nothing goes to flash */
    WiFi.setHostname(SMARTBIN_HOSTNAME);
    if (!joinNetwork()) {
        startAccessPoint();
    }
    logHeap("after WiFi start");

    startMdns();
    const bool http = httpStart();
    logHeap("after HTTP start");

    /* Last, so that WiFi, mDNS and HTTP already have their memory; it takes
     * its own only if enough stays free for the stream viewers. */
#if SMARTBIN_CLASSIFIER_ENABLE
    classifierStart();
#else
    Serial.println("classifier: not built in (SMARTBIN_CLASSIFIER_ENABLE=0)");
#endif
    if (http) {
        Serial.printf("ready: http://%s.local/ or http://%s/\n", SMARTBIN_HOSTNAME,
                      (WiFi.getMode() == WIFI_MODE_AP ? WiFi.softAPIP() : WiFi.localIP()).toString().c_str());
    }
}

void loop()
{
    updateSmartBin();

    httpPoll(10);
    wifiKeepAlive();
}
