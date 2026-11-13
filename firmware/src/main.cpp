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
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_timer.h>

#include "classifier.h"
#include "config.h"
#include "frames.h"
#if SMARTBIN_HTTP_ENABLE
#include "http.h"
#endif
#include "se.h"
#include "led.h"
#include "ultrasonic.h"
#include "iot_common.h"
#include "iot_provision.h"

/* FOR DEBUGGING OF MEMORY ONLY */
#include <esp_heap_caps.h>
void printMemory(const char *stage)
{
    Serial.printf("\n===== MEMORY: %s =====\n", stage);

    Serial.printf("Internal free: %u bytes\n",
        (unsigned)heap_caps_get_free_size(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    Serial.printf("Internal largest block: %u bytes\n",
        (unsigned)heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    Serial.printf("Internal minimum free: %u bytes\n",
        (unsigned)heap_caps_get_minimum_free_size(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    Serial.println("========================\n");
}

// Cloud communication with MQTT over TLS.
// Pipeline:
//   seq + distance_cm + item_detected + led_on + classification + trash_probability + rssi + uptime_s
//          --> ESP32 --(Wi-Fi, TLS, MQTT, port 8883)--> EMQX Cloud broker
//                                                               |
//                          Node-RED on your laptop  <-----------+  (subscribes to iot/<TEAM_ID>/#)
//                          dashboard + offline alert
//
// Topics (replace T00 with your team ID):
//   iot/T00/telemetry  JSON, every PERIOD_MS, QoS 0, not retained
//   iot/T00/status     "online" / "offline", retained. "offline" is the Last Will:
//                      the BROKER publishes it for you when your device disappears.
//
// Secrets (Wi-Fi password, MQTT password) are NOT in this file. They are typed once in the
// Serial Monitor and stored in NVS flash with the Preferences library.
//
// Serial commands at startup:  PROVISION (re-enter credentials), FORGET (erase them)
// Serial commands while running: HELP, STATUS, PUB, PROVISION, FORGET

// ---------------- Team settings (not secret) ----------------
#define TEAM_ID "T20"   // your team number from Canvas, e.g. "T07"

constexpr uint16_t MQTT_PORT        = 8883;    // MQTT over TLS
constexpr uint16_t MQTT_KEEPALIVE_S = 15;      // broker declares us dead after ~1.5 x this
constexpr uint32_t WIFI_RETRY_MS    = 20000;   // call WiFi.begin() again if still down
constexpr uint32_t BACKOFF_START_MS = 1000;    // first MQTT retry after 1 s ...
constexpr uint32_t BACKOFF_MAX_MS   = 30000;   // ... doubling up to 30 s

// TODO 6 (part 1): choose the publish period and JUSTIFY it in this comment (or your README).
//   Think about: how fast does your published data really change? How many messages per day
//   does your choice create (86,400,000 / PERIOD_MS)? What does the 72-hour reliability
//   test cost at this rate? How quickly must the dashboard react?
// Because our published data will change when having new item pushed on the lid or removed, and default  
// pushlishing following heartbeat for every 5 minutes for checking, we will set up PERIOD_MS to 300 s = 300000 ms.
// The number of messages per day which our choice create is 86,400,000 / 300000 approximates 288 messages/day.
// The 72-hour reliability test cost 3 * 288 approximates 864 messages/day at this rate + addition messages due to Smart Bin events.
// The dashboard must react every 5 minutes or any time a Smart Bin event occur.
constexpr uint32_t PERIOD_MS = 300000;   // placeholder: change it later when item pushed

// ---------------- Globals ----------------
struct Credentials {
  String wifiSsid, wifiPass;   // network
  String mqttHost;             // e.g. abc123.s1.eu.hivemq.cloud (no "mqtts://", no port)
  String mqttUser, mqttPass;   // EMQX Cloud credential (Access Management tab)
};
Credentials creds;

Preferences prefs;
constexpr const char* NVS_NAMESPACE = "iot-smartbin";   // max 15 characters

WiFiClientSecure net;          // TLS socket
PubSubClient mqtt(net);        // MQTT client running on top of the TLS socket

const String TOPIC_TELEMETRY = String("iot/") + TEAM_ID + "/telemetry";
const String TOPIC_STATUS    = String("iot/") + TEAM_ID + "/status";
String clientId;               // "iot-T00-<chip id>", unique per board

uint32_t backoffMs   = BACKOFF_START_MS;
uint32_t lastMqttTry = 0;
uint32_t seqNo       = 0;      // message counter: gaps in seq = lost messages
uint32_t pubOk = 0, pubFail = 0, reconnects = 0;

// Latest Smart Bin values for MQTT telemetry
float telemetryDistanceCm = 0.0f;
bool telemetryItemDetected = false;
bool telemetryLedOn = false;

const char* telemetryClassification = "unknown";
float telemetryTrashProbability = 0.0f;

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

// ============================================================================================
// Part B: credentials in NVS (Preferences)
// ============================================================================================

// Load credentials from NVS into `creds`. Returns true if the required ones are present.
bool loadCredentials() {
  // TODO 1: open the NVS namespace READ-ONLY: prefs.begin(NVS_NAMESPACE, true);
  //         read the five keys into creds with prefs.getString("key", ""):
  //           "wifi_ssid", "wifi_pass", "mqtt_host", "mqtt_user", "mqtt_pass"
  //         then prefs.end(). Return true only if wifi_ssid, mqtt_host and mqtt_user are
  //         not empty (an open Wi-Fi network may have an empty password).
  prefs.begin(NVS_NAMESPACE, true);
  creds.wifiSsid = prefs.getString("wifi_ssid", "");
  creds.wifiPass = prefs.getString("wifi_pass", "");
  creds.mqttHost = prefs.getString("mqtt_host", "");
  creds.mqttUser = prefs.getString("mqtt_user", "");
  creds.mqttPass = prefs.getString("mqtt_pass", "");
  prefs.end();

  Serial.printf("SSID: %s\n", creds.wifiSsid.c_str());
  return (creds.wifiSsid != "" && creds.mqttHost != "" && creds.mqttUser != "");
}

// Write `creds` to NVS.
void saveCredentials() {
  // TODO 2: open the namespace read-write (prefs.begin(NVS_NAMESPACE, false)), store the
  //         five values with prefs.putString("key", value) using the SAME key names as
  //         in TODO 1, then prefs.end().
  prefs.begin(NVS_NAMESPACE, false);
  prefs.putString("wifi_ssid", creds.wifiSsid);
  prefs.putString("wifi_pass", creds.wifiPass);
  prefs.putString("mqtt_host", creds.mqttHost);
  prefs.putString("mqtt_user", creds.mqttUser);
  prefs.putString("mqtt_pass", creds.mqttPass);
  prefs.end();
}

// Erase every key in our namespace (FORGET command). Given.
void forgetCredentials() {
  prefs.begin(NVS_NAMESPACE, false);
  prefs.clear();
  prefs.end();
  creds = Credentials();
  Serial.println("Credentials erased from NVS.");
}

void printCredentials() {
  Serial.print("  Wi-Fi SSID    : "); Serial.println(creds.wifiSsid);
  Serial.print("  Wi-Fi password: "); Serial.println(iotMasked(creds.wifiPass));
  Serial.print("  MQTT host     : "); Serial.println(creds.mqttHost);
  Serial.print("  MQTT username : "); Serial.println(creds.mqttUser);
  Serial.print("  MQTT password : "); Serial.println(iotMasked(creds.mqttPass));
}

// Ask for every value over Serial and save it. Blocking on purpose (setup / on request). Given.
void runProvisioning() {
  Serial.println();
  Serial.println("=== Provisioning ===");
  Serial.println("Values are stored in this board's NVS flash, never in your source code.");
  Serial.println("Type each value and press Enter.");
  do {
    creds.wifiSsid = iotAsk("Wi-Fi SSID:");
  } while (creds.wifiSsid.length() == 0);
  creds.wifiPass = iotAsk("Wi-Fi password (leave empty for an open network):");
  do {
    creds.mqttHost = iotCleanHost(iotAsk("MQTT host (HiveMQ Cluster URL, e.g. abc123.s1.eu.hivemq.cloud):"));
  } while (creds.mqttHost.length() == 0);
  do {
    creds.mqttUser = iotAsk("MQTT username:");
  } while (creds.mqttUser.length() == 0);
  creds.mqttPass = iotAsk("MQTT password:");

  saveCredentials();
  Serial.println("Saved to NVS:");
  printCredentials();
  Serial.println("Tip: type FORGET at startup to erase them (do this before you return the kit).");
}

// ============================================================================================
// Part C: MQTT over TLS
// ============================================================================================

void configureMqtt() {
  // TODO 3: set up the TLS socket and the MQTT client.
  //   (a) net.setInsecure();  with a LOUD comment saying what it means (see the handout).
  //   (b) mqtt.setServer(creds.mqttHost.c_str(), MQTT_PORT);
  //       (PubSubClient keeps the POINTER, so creds.mqttHost must not change afterwards.)
  //   (c) mqtt.setKeepAlive(MQTT_KEEPALIVE_S); mqtt.setSocketTimeout(5); mqtt.setBufferSize(512);
  
  // This connection is encrypted; however, we NOT YET verify the broker.
  net.setInsecure(); //LAB 5 ONLY (LAB 6: CA)
  mqtt.setServer(creds.mqttHost.c_str(), MQTT_PORT); //8883
  mqtt.setKeepAlive(MQTT_KEEPALIVE_S);               //15 s
  mqtt.setSocketTimeout(5);
  mqtt.setBufferSize(512);
  
}

const char* mqttStateText(int s) {
  switch (s) {
    case MQTT_CONNECTION_TIMEOUT:      return "-4 CONNECTION_TIMEOUT (no answer: host/port/firewall?)";
    case MQTT_CONNECTION_LOST:         return "-3 CONNECTION_LOST (network dropped)";
    case MQTT_CONNECT_FAILED:          return "-2 CONNECT_FAILED (TCP/TLS failed: host name? Wi-Fi blocks 8883?)";
    case MQTT_DISCONNECTED:            return "-1 DISCONNECTED";
    case MQTT_CONNECTED:               return "0 CONNECTED";
    case MQTT_CONNECT_BAD_PROTOCOL:    return "1 BAD_PROTOCOL";
    case MQTT_CONNECT_BAD_CLIENT_ID:   return "2 BAD_CLIENT_ID";
    case MQTT_CONNECT_UNAVAILABLE:     return "3 UNAVAILABLE (broker busy)";
    case MQTT_CONNECT_BAD_CREDENTIALS: return "4 BAD_CREDENTIALS (username/password)";
    case MQTT_CONNECT_UNAUTHORIZED:    return "5 UNAUTHORIZED (credential lacks permission)";
    default:                           return "unknown";
  }
}

// One connection attempt. Returns true when connected and "online" was published.
bool mqttConnect() {
  Serial.print("MQTT: connecting to ");
  Serial.print(creds.mqttHost);
  Serial.print(":");
  Serial.print(MQTT_PORT);
  Serial.print(" as ");
  Serial.println(clientId);

  // TODO 4: connect WITH a Last Will, then announce that we are online.
  //   (a) mqtt.connect(clientId, user, password, willTopic, willQos, willRetain, willMessage)
  //       Will: topic TOPIC_STATUS, QoS 1, retained true, message "offline".
  //       Use .c_str() for the String values. If it returns false, return false.
  //   (b) publish "online" to TOPIC_STATUS with retained = true, so a dashboard that starts
  //       later still sees the current state. (PubSubClient publishes at QoS 0 only.)
  if(mqtt.connect(clientId.c_str(), creds.mqttUser.c_str(), creds.mqttPass.c_str(), TOPIC_STATUS.c_str(), 1, true, "offline")) {
    mqtt.publish(TOPIC_STATUS.c_str(), "online", true);

    return true;
  } 

  return false;
}

// Called every pass of loop(). Never blocks for long, except inside one connect attempt.
void maintainWiFi() {
  static uint32_t lastBegin = 0;
  static bool started = false, wasUp = false;
  const bool up = (WiFi.status() == WL_CONNECTED);
  if (up && !wasUp) { Serial.print("Wi-Fi: connected, IP "); Serial.println(WiFi.localIP()); }
  if (!up && wasUp) Serial.println("Wi-Fi: connection lost");
  wasUp = up;
  if (!up && (!started || millis() - lastBegin >= WIFI_RETRY_MS)) {
    started = true;
    lastBegin = millis();
    Serial.print("Wi-Fi: connecting to ");
    Serial.println(creds.wifiSsid);
    WiFi.begin(creds.wifiSsid.c_str(), creds.wifiPass.c_str());
  }
}

void maintainMqtt() {
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;

  // TODO 5: reconnect with exponential backoff.
  //   If less than backoffMs has passed since lastMqttTry, return (do NOT block).
  //   Otherwise remember the time, call mqttConnect().
  //     success -> print "MQTT: connected", reset backoffMs to BACKOFF_START_MS, reconnects++
  //     failure -> print mqttStateText(mqtt.state()), double backoffMs (max BACKOFF_MAX_MS)
  //                and add a little jitter, e.g. + (millis() % 500), so 40 teams do not all
  //                retry at the same instant after the router reboots.
  if ((millis() - lastMqttTry) < backoffMs) {
    return;
  }
  else {
    lastMqttTry = millis();
    if (mqttConnect()) {
      Serial.println("MQTT: connected");
      printMemory("AFTER MQTT CONNECTION"); // for debugging memory only

      backoffMs = BACKOFF_START_MS;
      reconnects++;
    }
    else {
      Serial.println(mqttStateText(mqtt.state()));
      backoffMs = min(2 * backoffMs, BACKOFF_MAX_MS) + (millis() % 500);
    }
  }
}

// Build one JSON message and publish it. Returns true if PubSubClient accepted it.
bool publishTelemetry() {
  if (!mqtt.connected()) return false;

  // TODO 6 (part 2): format the JSON payload into buf with snprintf, e.g.
  //   {"seq":42,"temp_c":23.41,"press_hpa":1012.60,"pot_pct":37,"rssi":-61,"uptime_s":420}
  //   (temp and press are already strings; use readPotPercent(), WiFi.RSSI(), millis()/1000,
  //    and ++seqNo). Then publish it to TOPIC_TELEMETRY, NOT retained, and return the result.
  char buf[256];

  snprintf(
      buf,
      sizeof(buf),
      "{"
      "\"seq\":%lu,"
      "\"distance_cm\":%.2f,"
      "\"item_detected\":%s,"
      "\"led_on\":%s,"
      "\"classification\":\"%s\","
      "\"trash_probability\":%.4f,"
      "\"rssi\":%d,"
      "\"uptime_s\":%lu"
      "}",
      (unsigned long)++seqNo,
      telemetryDistanceCm,
      telemetryItemDetected ? "true" : "false",
      telemetryLedOn ? "true" : "false",
      telemetryClassification,
      telemetryTrashProbability,
      WiFi.RSSI(),
      (unsigned long)(millis() / 1000)
  );

  if (mqtt.publish(TOPIC_TELEMETRY.c_str(), buf, false)) {
    Serial.printf("PUB %s %s\n",TOPIC_TELEMETRY.c_str(), buf);
    
    return true;
  }

  return false;
}

// Helper function to publish telemetry for Smart Bin event's occuring
void publishEvent(const char* eventName)
{
    if (!mqtt.connected()) {
        Serial.printf("MQTT: cannot publish event %s; disconnected\n", eventName);
        return;
    }

    if (publishTelemetry()) {
        pubOk++;
        Serial.printf("MQTT event published: %s\n", eventName);
    }
    else {
        pubFail++;
    }
}

// ============================================================================================
// Serial console (given)
// ============================================================================================

void printHelp() {
  Serial.println("Commands: HELP | STATUS | PUB (publish now) | PROVISION | FORGET");
}

void printStatus() {
  Serial.print("Team "); Serial.print(TEAM_ID); Serial.print("  client id "); Serial.println(clientId);
  printCredentials();
  Serial.print("  Wi-Fi: "); Serial.println(WiFi.status() == WL_CONNECTED ? "connected" : "down");
  Serial.print("  MQTT : "); Serial.println(mqttStateText(mqtt.state()));
  Serial.print("  published ok/failed: "); Serial.print(pubOk); Serial.print("/"); Serial.print(pubFail);
  Serial.print("  reconnects: "); Serial.println(reconnects);
  Serial.print("  period: "); Serial.print(PERIOD_MS); Serial.println(" ms");
}

// A clean DISCONNECT tells the broker "I left on purpose", so it does NOT send the Last Will.
// That is why we publish "offline" ourselves before a planned disconnect.
void goOfflineCleanly() {
  if (mqtt.connected()) {
    mqtt.publish(TOPIC_STATUS.c_str(), "offline", true);
    mqtt.disconnect();
  }
}

void handleCommand(String line) {
  line.trim();
  line.toUpperCase();
  if (line.length() == 0) return;
  if (line == "HELP")   { printHelp(); return; }
  if (line == "STATUS") { printStatus(); return; }
  if (line == "PUB") {
    if (!mqtt.connected()) { Serial.println("ERR not connected to the broker"); return; }
    if (publishTelemetry()) pubOk++; else pubFail++;
    return;
  }
  if (line == "FORGET") { goOfflineCleanly(); forgetCredentials(); Serial.println("Rebooting..."); ESP.restart(); return; }
  if (line == "PROVISION") { goOfflineCleanly(); runProvisioning(); Serial.println("Rebooting..."); ESP.restart(); return; }
  Serial.println("ERR unknown command. Type HELP");
}

void pollConsole() {
  static String buf;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handleCommand(buf); buf = ""; continue; }
    if (buf.length() < 60) buf += c;
  }
}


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
    if (!(WiFi.getMode() & WIFI_MODE_STA) ||
        WiFi.isConnected() ||
        millis() - s_lastReconnect < kReconnectMs) {
        return;
    }

    s_lastReconnect = millis();

    Serial.println("wifi: reconnecting to hotspot");

    WiFi.reconnect();
}

bool joinNetwork()
{
    if (creds.wifiSsid.length() == 0) {
        Serial.println("wifi: no saved hotspot credentials");
        return false;
    }

    WiFi.mode(WIFI_AP_STA);
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);

    Serial.printf("wifi: joining \"%s\"\n", creds.wifiSsid.c_str());

    WiFi.begin(creds.wifiSsid.c_str(), creds.wifiPass.c_str());

    const uint32_t start = millis();

    while (millis() - start < SMARTBIN_WIFI_STA_TIMEOUT_S * 1000UL) {

        if (WiFi.isConnected()) {
            Serial.printf(
                "wifi: connected, IP %s\n",
                WiFi.localIP().toString().c_str()
            );

            return true;
        }

        delay(100);
    }

    Serial.println("wifi: hotspot connection timeout");

    WiFi.disconnect(false);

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
    WiFi.mode(WIFI_AP_STA);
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

            telemetryDistanceCm = ultrasonicReadDistance();

            if (telemetryDistanceCm > 0 &&
                telemetryDistanceCm <= SMARTBIN_DETECT_DISTANCE_CM) {

                s_detectionCount++;

                Serial.printf(
                    "ultrasonic: %.2f cm (%d/%d)\n",
                    telemetryDistanceCm,
                    s_detectionCount,
                    kRequiredDetections
                );
            }
            else {
                s_detectionCount = 0;
            }

            if (s_detectionCount >= kRequiredDetections) {

                Serial.println("bin: item detected!");

                telemetryItemDetected = true;
                telemetryLedOn = true;
                ledOn();

                publishEvent("item_detected");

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
            printMemory("AFTER CLASSIFIER"); //for debugging memory only

            if (error == ClassifyError::None) {

                telemetryClassification =
                    result.trash ? "trash" : "recyclable";

                telemetryTrashProbability =
                    result.trash_probability;

                Serial.printf(
                    "RESULT: %s (probability: %.4f)\n",
                    telemetryClassification,
                    telemetryTrashProbability
                );
            }
            else {
                telemetryClassification = "unknown";
                telemetryTrashProbability = 0.0f;

                switch (error) {
                    case ClassifyError::None:
                        break;

                    case ClassifyError::NotReady:
                        Serial.println("classifier: NOT READY - initialization failed");
                        break;

                    case ClassifyError::CameraError:
                        Serial.println("classifier: CAMERA ERROR");
                        break;

                    case ClassifyError::NoFrame:
                        Serial.println("classifier: NO FRESH FRAME");
                        break;

                    case ClassifyError::Failed:
                        Serial.println("classifier: PROCESSING FAILED");
                        break;
                }
            }

#else
            Serial.println("classifier: disabled");
#endif

            ledOff();
            telemetryLedOn = false;

            Serial.println("bin: processing complete; waiting for removal");

            // Publish classification result
            publishEvent("classification_complete");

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

            // Read ultrasonic distance only once
            telemetryDistanceCm = ultrasonicReadDistance();

            // Item is removed when no valid object is detected
            if (telemetryDistanceCm < 0 ||
                telemetryDistanceCm > SMARTBIN_DETECT_DISTANCE_CM) {

                Serial.println("bin: item removed; ready");

                telemetryItemDetected = false;
                telemetryDistanceCm = -1.0f;

                telemetryClassification = "unknown";
                telemetryTrashProbability = 0.0f;

                s_binState = WAITING_FOR_ITEM;
                s_detectionCount = 0;

                publishEvent("item_removed");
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

    // =====================================================
    // MQTT CREDENTIAL PROVISIONING
    // =====================================================

    Serial.println();
    Serial.println("=== Smart Bin MQTT Setup ===");

    Serial.println(
        "Type PROVISION or FORGET within 3 seconds..."
    );

    String cmd = iotReadLine(3000);
    cmd.trim();
    cmd.toUpperCase();

    if (cmd == "FORGET") {
        forgetCredentials();
    }

    bool haveCreds = loadCredentials();

    if (cmd == "PROVISION" || !haveCreds) {

        Serial.println("MQTT credentials missing.");

        runProvisioning();

    }
    else {

        Serial.println("MQTT credentials loaded from NVS.");

        printCredentials();

    }

    // =====================================================
    // MQTT CLIENT INITIALIZATION
    // =====================================================

    uint64_t chip = ESP.getEfuseMac();

    char idbuf[32];

    snprintf(
        idbuf,
        sizeof(idbuf),
        "smartbin-%08lX",
        (unsigned long)(chip & 0xFFFFFFFF)
    );

    clientId = idbuf;

    configureMqtt();

    Serial.printf("MQTT client ID: %s\n", clientId.c_str());
    
    WiFi.persistent(false); /* settings come from config.h only; nothing goes to flash */
    WiFi.setHostname(SMARTBIN_HOSTNAME);

    if (!joinNetwork()) {
        startAccessPoint();
    }
    logHeap("after WiFi start");

    startMdns();

#if SMARTBIN_HTTP_ENABLE
    const bool http = httpStart();
    logHeap("after HTTP start");
#else
    Serial.println("HTTP server disabled: TinyML-only mode (SMARTBIN_HTTP_ENABLE=0)");
    logHeap("after HTTP disabled");
#endif

    /* Last, so that WiFi, mDNS and HTTP already have their memory; it takes
     * its own only if enough stays free for the stream viewers. */
#if SMARTBIN_CLASSIFIER_ENABLE
    classifierStart();
#else
    Serial.println("classifier: not built in (SMARTBIN_CLASSIFIER_ENABLE=0)");
#endif
#if SMARTBIN_HTTP_ENABLE
    if (http) {
        Serial.printf("ready: http://%s.local/ or http://%s/\n", SMARTBIN_HOSTNAME,
                      (WiFi.getMode() == WIFI_MODE_AP ? WiFi.softAPIP() : WiFi.localIP()).toString().c_str());
    }
#endif
}

void loop()
{
    static uint32_t lastMemoryPrint = 0;

    /* for debugging memory only */
    if (millis() - lastMemoryPrint >= 30000) {
        lastMemoryPrint = millis();

        printMemory("PERIODIC CHECK");
    }

    updateSmartBin();

    pollConsole();

    wifiKeepAlive();

    maintainMqtt();

    mqtt.loop();

    static uint32_t lastPub = 0;

    if (millis() - lastPub >= PERIOD_MS) {
        lastPub = millis();

        if (mqtt.connected()) {
            if (publishTelemetry()) {
                pubOk++;
            }
            else {
                pubFail++;
            }
        }
    }

#if SMARTBIN_HTTP_ENABLE
    httpPoll(10);
#endif
}
