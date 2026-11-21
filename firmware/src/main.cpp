/*
 * main.cpp - boot order, WiFi, mDNS and MQTT over TLS; the rest is in
 * frames, http, classifier and se.
 *
 * setup(): buses, the optional secure-element probe, the frame buffers (while
 * the heap is still in one piece), MQTT credentials, WiFi, mDNS, HTTP (if
 * SMARTBIN_HTTP_ENABLE), then the classifier with what memory is left.
 * loop() runs the bin's state machine, keeps the STA link and the MQTT
 * connection up, and answers HTTP requests when HTTP is on.
 */
#include <Arduino.h>
#include <ESPmDNS.h>
#include <SPI.h>
#include <WiFi.h>
//#include <WiFiClientSecure.h>
#include <ArduinoBearSSL.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <Wire.h>
#include <SparkFun_ATECCX08a_Arduino_Library.h>
#include <mbedtls/md.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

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
#if SMARTBIN_SERVO_ENABLE
#include <ESP32Servo.h>
#endif

/* With verification on and include/mqtt_ca.h present, the broker's CA is
 * added to ArduinoBearSSL's built-in roots (firmware/README.md "Cloud (MQTT
 * over TLS)" says how to make the header). */
#if SMARTBIN_MQTT_TLS_VERIFY && __has_include("mqtt_ca.h")
#include <BearSSLTrustAnchors.h> /* the built-in roots: TAs, TAs_NUM */
#include "mqtt_ca.h"             /* the broker's CA: MQTT_CA_TAs, MQTT_CA_TAs_NUM */
#define SMARTBIN_MQTT_HAVE_CA 1
#else
#define SMARTBIN_MQTT_HAVE_CA 0
#endif

namespace {
void logHeap(const char *when); /* defined further down */
}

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
constexpr uint32_t TLS_CONNECT_TIMEOUT_MS = 10000; // cap on TLS handshake + CONNACK (TCP has its own 3 s)
// The clock counts as set from 2026-01-01 00:00 UTC; before SNTP answers it is near 1970.
constexpr time_t   CLOCK_VALID_FROM = 1767225600;

// ATECC secure-element state gloval variables
ATECCX08A atecc;

bool eccSigning = false;

uint8_t devicePubKey[64];

uint32_t sigOk = 0;
uint32_t sigFail = 0;

const String TOPIC_SIG = String("iot/") + TEAM_ID + "/telemetry/sig";
const String TOPIC_PUBKEY = String("iot/") + TEAM_ID + "/pubkey";

// New read-only ATECC608A diagnostic information
const SeInfo* secureElementInfo = nullptr;
bool secureElementDetected = false;
bool secureElementProvisioned = false;

// Helper function for secure-element state
void toHex(const uint8_t* data, size_t len, char* out)
{
    static const char* digits = "0123456789abcdef";

    for (size_t i = 0; i < len; i++) {
        out[2 * i]     = digits[data[i] >> 4];
        out[2 * i + 1] = digits[data[i] & 0x0F];
    }

    out[2 * len] = '\0';
}

// ============================================================================================
// Part C: device key on the ATECC608A (read-only use, never lock anything)
// ============================================================================================

void initSecureElement() {
  if (!atecc.begin(IoTPins::ATECC608A_ADDR, Wire, Serial)) {
    Serial.println("ATECC608A not found at 0x60 (check the Qwiic cable). Continuing without signing.");
    return;
  }

  // TODO 3: read the configuration zone (a READ, it changes nothing) with
  //         atecc.readConfigZone(false), then check atecc.configLockStatus and
  //         atecc.dataOTPLockStatus. If either is false, print exactly
  //         "ATECC608A NOT PROVISIONED — ask a TA (do not lock it yourself)" and return.
  //         NEVER call writeConfigSparkFun(), lockConfig(), lockDataAndOTP(), lockDataSlot0(),
  //         lock() or createNewKeyPair(): locking is permanent and the kit is reused.
  //         Also print the serial number (atecc.serialNumber, SERIAL_NUMBER_SIZE bytes, use toHex)
  //         and the three lock flags (configLockStatus, dataOTPLockStatus, slot0LockStatus).
  //         Replace the two placeholder lines below.
  if (atecc.readConfigZone(false)) {
    if (!atecc.configLockStatus || !atecc.dataOTPLockStatus) {
      Serial.println("ATECC608A NOT PROVISIONED — ask a TA (do not lock it yourself)");
      return;
    }
    else {
      char out[2 * SERIAL_NUMBER_SIZE + 1];
      toHex(atecc.serialNumber, SERIAL_NUMBER_SIZE, out);
      Serial.printf("ATECC608A serial %s\n   config zone locked: %s  data/OTP locked   : %s  slot 0 locked     : %s. \n", out, atecc.configLockStatus ? "yes" : "no", atecc.dataOTPLockStatus ? "yes" : "no", atecc.slot0LockStatus ? "yes" : "no");
    }
  }
  else {
        Serial.println("ATECC608A: failed to read configuration zone");
        return;
  }

  // TODO 4: read the public key that matches the private key in slot 0 with
  //         atecc.generatePublicKey(0, false). It lands in atecc.publicKey64Bytes (X||Y).
  //         Copy it to devicePubKey, print it as hex, and set eccSigning = true.
  //         (generatePublicKey computes the public half; the private key never leaves the chip.)
  if (atecc.generatePublicKey(0, false)) {

      memcpy(devicePubKey, atecc.publicKey64Bytes, 64);

      eccSigning = true;

      char hex[129];

      toHex(devicePubKey, 64, hex);

      Serial.printf(
          "ATECC608A public key (X||Y):\n%s\n",
          hex
      );
  }
  

}

// The signing function for ATECC
bool signPayload(const char* payload, char* sigHex)
{
    uint8_t digest[32] = {};

    const mbedtls_md_info_t* md =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);

    if (md == nullptr) {
        return false;
    }

    // Hash the exact JSON payload using SHA-256.
    if (mbedtls_md(
            md,
            (const unsigned char*)payload,
            strlen(payload),
            digest) != 0) {
        return false;
    }

    // Sign the digest using the private key in ATECC608A slot 0.
    if (!atecc.createSignature(digest, 0)) {
        return false;
    }

    // Convert the 64-byte r||s signature into 128 hexadecimal characters.
    toHex(atecc.signature, 64, sigHex);

    return true;
}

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

// The plain TCP socket under BearSSL: a WiFiClient with two additions.
// BearSSLClient runs the TLS handshake by polling read() in a tight loop
// (BearSSLClient::connectSSL -> br_sslio_flush), with no timeout and no yield.
//  - While guarded (mqttConnect() guards each attempt), a read that finds no
//    data sleeps one tick, so lower-priority tasks still get the CPU, and once
//    the deadline has passed connected() says false: BearSSL then fails with
//    BR_ERR_IO instead of waiting forever for a broker that went quiet.
//  - It remembers whether the TCP connect worked, so a failed attempt can be
//    reported as TCP (DNS, network, port 8883) or as TLS.
class TcpForTls : public WiFiClient {
public:
  using WiFiClient::connect;
  using WiFiClient::read;

  int connect(const char *host, uint16_t port) override {
    tcpUp = (WiFiClient::connect(host, port) == 1);
    return tcpUp ? 1 : 0;
  }
  int read(uint8_t *buf, size_t size) override {
    const int n = WiFiClient::read(buf, size);
    if (n <= 0 && guarded) vTaskDelay(1);
    return n;
  }
  uint8_t connected() override {
    if (guarded && (int32_t)(millis() - deadline) >= 0) {
      timedOut = true;
      return 0;
    }
    return WiFiClient::connected();
  }
  void guard(uint32_t ms) {
    deadline = millis() + ms;
    guarded = true;
    timedOut = false;
    tcpUp = false;
  }
  void unguard() { guarded = false; }

  bool tcpUp = false;     // the last connect() reached the broker's port
  bool timedOut = false;  // the guard ran out during the last attempt

private:
  bool guarded = false;
  uint32_t deadline = 0;
};

// MQTT over TLS, all three static: the TLS buffers and BearSSL's state live
// inside `tls` (sizeof(BearSSLClient), printed at boot), so they are fixed at
// link time, already gone from the heap the classifier checks at the end of
// setup(), and nothing is allocated at connect time. BearSSLClient(Client&)
// loads ArduinoBearSSL's built-in trust anchors; configureMqtt() decides
// whether they are used (SMARTBIN_MQTT_TLS_VERIFY).
TcpForTls tcp;                 // TCP socket
BearSSLClient tls(tcp);        // TLS on top of it (BearSSL)
PubSubClient mqtt(tls);        // MQTT client running on top of the TLS socket
uint32_t mqttAttempts = 0;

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
// Why there is no prediction: set by a failed classification, cleared by the next item or its
// removal (the same lifetime as classification = "unknown"). nullptr = no error; they are sent
// as "classify_error" (NOT_READY, CAMERA_ERROR, NO_FRAME, FAILED, or DISABLED in a build
// without the classifier) and, for NOT_READY, "classify_error_detail" (the classifier's own
// reason, e.g. ESP_ERR_NO_MEM).
const char* telemetryClassifyError = nullptr;
const char* telemetryClassifyErrorDetail = nullptr;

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

#if !SMARTBIN_MQTT_TLS_VERIFY
// ********************************************************************************************
// * NO BROKER VERIFICATION (SMARTBIN_MQTT_TLS_VERIFY=0, the default; LAB 5 ONLY, LAB 6: CA)   *
// * The connection is encrypted, but ANY server that answers on the broker's name is         *
// * accepted: no trust anchor, no expiry date, no host name check. Whoever can spoof DNS or  *
// * run the Wi-Fi can pose as the broker and read the MQTT username, password and telemetry. *
// * This is what net.setInsecure() did with WiFiClientSecure before.                          *
// ********************************************************************************************
//
// ArduinoBearSSL has no switch for this: BearSSLClient::setInsecure(SNI::Insecure) turns OFF
// SNI (the host name in the ClientHello, which cloud brokers route on) and leaves
// verification ON, so it is not used. Instead this BearSSL X.509 engine accepts any chain and
// only decodes the server's own (first) certificate with br_x509_decoder, to hand its public
// key to the handshake. The host name still goes out as SNI.
namespace {
struct AcceptAnyX509 {
  const br_x509_class *vtable;      // first member: BearSSL passes &vtable as the context
  br_x509_decoder_context decoder;  // the server's certificate
  uint32_t certs;                   // certificates seen in this chain
};
AcceptAnyX509 acceptAny;            // one TLS connection, so one engine

void acceptAnyStartChain(const br_x509_class **, const char *) { acceptAny.certs = 0; }
void acceptAnyStartCert(const br_x509_class **, uint32_t) {
  if (acceptAny.certs == 0) br_x509_decoder_init(&acceptAny.decoder, nullptr, nullptr);
}
void acceptAnyAppend(const br_x509_class **, const unsigned char *buf, size_t len) {
  if (acceptAny.certs == 0) br_x509_decoder_push(&acceptAny.decoder, buf, len);
}
void acceptAnyEndCert(const br_x509_class **) { acceptAny.certs++; }
unsigned acceptAnyEndChain(const br_x509_class **) {
  if (acceptAny.certs == 0) return BR_ERR_X509_EMPTY_CHAIN;
  return (unsigned)br_x509_decoder_last_error(&acceptAny.decoder);  // 0 once the key is decoded
}
const br_x509_pkey *acceptAnyGetPkey(const br_x509_class *const *, unsigned *usages) {
  if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;  // no key-usage check either
  return br_x509_decoder_get_pkey(&acceptAny.decoder);
}
const br_x509_class acceptAnyClass = {
  sizeof(AcceptAnyX509), acceptAnyStartChain, acceptAnyStartCert, acceptAnyAppend,
  acceptAnyEndCert,      acceptAnyEndChain,   acceptAnyGetPkey,
};

// A BearSSLClient profile: the library's default (all cipher suites and algorithms), then the
// engine above in place of the verifying br_x509_minimal one.
void acceptAnyProfile(br_ssl_client_context *cc, br_x509_minimal_context *xc,
                      const br_x509_trust_anchor *tas, size_t numTas) {
  br_ssl_client_init_full(cc, xc, tas, numTas);
  acceptAny.vtable = &acceptAnyClass;
  br_ssl_engine_set_x509(&cc->eng, &acceptAny.vtable);
}
} // namespace
#endif

#if SMARTBIN_MQTT_HAVE_CA
br_x509_trust_anchor trustAnchors[TAs_NUM + MQTT_CA_TAs_NUM];  // built-in roots + broker CA
#endif

bool clockValid() { return time(nullptr) >= CLOCK_VALID_FROM; }

// ArduinoBearSSL asks this for the time (seconds since 1970) at each handshake, to check
// certificate dates. 0 until SNTP has answered; the verifying build does not connect before.
unsigned long tlsTime() { return clockValid() ? (unsigned long)time(nullptr) : 0; }

// SNTP once Wi-Fi is up, and one log line when the clock is first set.
void serviceClock() {
  static bool started = false, logged = false;
  if (!started) {
    started = true;
    configTime(0, 0, SMARTBIN_NTP_SERVER_1, SMARTBIN_NTP_SERVER_2);
    Serial.printf("time: SNTP started (%s, %s)\n", SMARTBIN_NTP_SERVER_1, SMARTBIN_NTP_SERVER_2);
  }
  if (!logged && clockValid()) {
    logged = true;
    const time_t now = time(nullptr);
    struct tm utc;
    gmtime_r(&now, &utc);
    char when[24];
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &utc);
    Serial.printf("time: clock set by SNTP: %s\n", when);
  }
}

// BearSSL's last error (bearssl_ssl.h, bearssl_x509.h): name and what it usually means.
const char *tlsErrorText(int err) {
  switch (err) {
    case BR_ERR_OK:                    return "OK";
    case BR_ERR_TOO_LARGE:             return "TOO_LARGE (a TLS record from the broker is bigger than the input buffer; README: BEAR_SSL_CLIENT_IBUF_SIZE)";
    case BR_ERR_BAD_FRAGLEN:           return "BAD_FRAGLEN (the broker answered the max_fragment_length request wrongly)";
    case BR_ERR_IO:                    return "IO (the socket closed, or the attempt timed out)";
    case BR_ERR_UNSUPPORTED_VERSION:   return "UNSUPPORTED_VERSION (no common TLS version; BearSSL has 1.0-1.2, no 1.3)";
    case BR_ERR_BAD_CIPHER_SUITE:      return "BAD_CIPHER_SUITE (no common cipher suite)";
    case BR_ERR_BAD_SIGNATURE:         return "BAD_SIGNATURE (the broker's key exchange signature does not verify)";
    case BR_ERR_WRONG_KEY_USAGE:       return "WRONG_KEY_USAGE (the certificate's key may not be used this way)";
    case BR_ERR_X509_EMPTY_CHAIN:      return "X509_EMPTY_CHAIN (the broker sent no certificate)";
    case BR_ERR_X509_NOT_TRUSTED:      return "X509_NOT_TRUSTED (the chain ends at no trust anchor; README: add the broker's CA)";
    case BR_ERR_X509_EXPIRED:          return "X509_EXPIRED (a certificate is expired or not yet valid; is the clock right?)";
    case BR_ERR_X509_TIME_UNKNOWN:     return "X509_TIME_UNKNOWN (no time to check certificate dates)";
    case BR_ERR_X509_BAD_SERVER_NAME:  return "X509_BAD_SERVER_NAME (the certificate is not for this host name)";
    case BR_ERR_X509_BAD_SIGNATURE:    return "X509_BAD_SIGNATURE (a certificate's signature does not verify)";
    case BR_ERR_X509_NOT_CA:           return "X509_NOT_CA (an intermediate is not a CA)";
    case BR_ERR_X509_WEAK_PUBLIC_KEY:  return "X509_WEAK_PUBLIC_KEY";
    case BR_ERR_X509_UNSUPPORTED:      return "X509_UNSUPPORTED (an algorithm or key type BearSSL lacks)";
    case BR_ERR_X509_LIMIT_EXCEEDED:   return "X509_LIMIT_EXCEEDED (a certificate field is over BearSSL's limits)";
    default: break;
  }
  if (err >= BR_ERR_SEND_FATAL_ALERT) return "SEND_FATAL_ALERT (we aborted; alert = code - 512)";
  if (err >= BR_ERR_RECV_FATAL_ALERT) return "RECV_FATAL_ALERT (the broker aborted; alert = code - 256: 40 handshake_failure, 112 unrecognized_name)";
  if (err >= BR_ERR_X509_OK)          return "X509 error (bearssl_x509.h)";
  return "TLS protocol error (bearssl_ssl.h)";
}

void printTlsError() {
  const int err = tls.errorCode();
  if (err != BR_ERR_OK) Serial.printf("TLS: BearSSL error %d %s\n", err, tlsErrorText(err));
}

void configureMqtt() {
  // TODO 3: set up the TLS socket and the MQTT client.
  //   (a) net.setInsecure();  with a LOUD comment saying what it means (see the handout).
  //   (b) mqtt.setServer(creds.mqttHost.c_str(), MQTT_PORT);
  //       (PubSubClient keeps the POINTER, so creds.mqttHost must not change afterwards.)
  //   (c) mqtt.setKeepAlive(MQTT_KEEPALIVE_S); mqtt.setSocketTimeout(5); mqtt.setBufferSize(512);

#if SMARTBIN_MQTT_TLS_VERIFY
#if SMARTBIN_MQTT_HAVE_CA
  memcpy(trustAnchors, TAs, sizeof(TAs));
  memcpy(trustAnchors + TAs_NUM, MQTT_CA_TAs, sizeof(MQTT_CA_TAs));
  tls.setTrustAnchors(trustAnchors, TAs_NUM + MQTT_CA_TAs_NUM);
  Serial.printf("MQTT: TLS verifies the broker: %d built-in roots + %d from mqtt_ca.h\n", TAs_NUM,
                MQTT_CA_TAs_NUM);
#else
  Serial.println("MQTT: TLS verifies the broker against ArduinoBearSSL's built-in roots");
#endif
#else
  // This connection is encrypted; however, we do NOT verify the broker (see the box above).
  tls.setProfile(acceptAnyProfile); //LAB 5 ONLY (LAB 6: CA)
  Serial.println("MQTT: *** TLS does NOT verify the broker (SMARTBIN_MQTT_TLS_VERIFY=0) ***");
#endif
  ArduinoBearSSL.onGetTime(tlsTime);
  Serial.printf("MQTT: TLS by BearSSL, %u bytes of static RAM (input buffer %u, output %u)\n",
                (unsigned)sizeof(tls), (unsigned)BEAR_SSL_CLIENT_IBUF_SIZE,
                (unsigned)BEAR_SSL_CLIENT_OBUF_SIZE);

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
// Logs for the hardware test: heap before and after, how long the attempt took, the loop
// task's spare stack after the first handshake (BearSSL runs it on this stack), and on
// failure whether TCP or TLS failed, with BearSSL's error code.
bool mqttConnect() {
  mqttAttempts++;
  Serial.printf("MQTT: attempt %lu: connecting to %s:%u as %s\n", (unsigned long)mqttAttempts,
                creds.mqttHost.c_str(), (unsigned)MQTT_PORT, clientId.c_str());
  logHeap("before MQTT connect");

  // TODO 4: connect WITH a Last Will, then announce that we are online.
  //   (a) mqtt.connect(clientId, user, password, willTopic, willQos, willRetain, willMessage)
  //       Will: topic TOPIC_STATUS, QoS 1, retained true, message "offline".
  //       Use .c_str() for the String values. If it returns false, return false.
  //   (b) publish "online" to TOPIC_STATUS with retained = true, so a dashboard that starts
  //       later still sees the current state. (PubSubClient publishes at QoS 0 only.)
  const uint32_t start = millis();
  tcp.guard(TLS_CONNECT_TIMEOUT_MS);
  const bool ok = mqtt.connect(clientId.c_str(), creds.mqttUser.c_str(), creds.mqttPass.c_str(),
                               TOPIC_STATUS.c_str(), 1, true, "offline");
  tcp.unguard();
  const unsigned long ms = millis() - start;

  if (ok) {

      mqtt.publish(TOPIC_STATUS.c_str(), "online", true);

      // Publish the device public key for signature verification.
      if (eccSigning) {

          char hex[129];

          toHex(devicePubKey, 64, hex);

          mqtt.publish(
              TOPIC_PUBKEY.c_str(),
              hex,
              true
          );

          Serial.println("ATECC608A public key published");
      }

      Serial.printf("MQTT: connected in %lu ms\n", ms);
  } else {
    Serial.printf("MQTT: connect failed after %lu ms: %s\n", ms, mqttStateText(mqtt.state()));
    if (!tcp.tcpUp) {
      Serial.println("TLS: not started: the TCP connect failed (DNS name, network, or port 8883 blocked)");
    } else {
      if (tcp.timedOut) {
        Serial.printf("TLS: attempt cut off at the %lu ms limit\n", (unsigned long)TLS_CONNECT_TIMEOUT_MS);
      }
      printTlsError();
    }
    tcp.stop();  // a failed handshake leaves the TCP socket open
  }
  logHeap("after MQTT connect");

  static bool stackLogged = false;
  if (ok && !stackLogged) {
    stackLogged = true;
    Serial.printf("loop stack: %u of %u bytes never used (after the first TLS handshake)\n",
                  (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)getArduinoLoopTaskStackSize());
  }
  return ok;
}

// Called every pass of loop(). Never blocks for long, except inside one connect attempt.
/*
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
*/

void maintainMqtt() {
  static bool wasConnected = false;
  const bool connected = mqtt.connected();  // notices a dropped link and closes it
  if (wasConnected && !connected) {
    Serial.printf("MQTT: connection lost: %s\n", mqttStateText(mqtt.state()));
    printTlsError();
  }
  wasConnected = connected;
  if (WiFi.status() != WL_CONNECTED) return;
  serviceClock();
  if (connected) return;

#if SMARTBIN_MQTT_TLS_VERIFY
  // Certificate dates cannot be checked before SNTP has set the clock: wait, without blocking.
  if (!clockValid()) {
    static bool waitLogged = false;
    if (!waitLogged) {
      waitLogged = true;
      Serial.println("MQTT: waiting for the SNTP time before connecting (certificate dates)");
    }
    return;
  }
#endif

  // TODO 5: reconnect with exponential backoff.
  //   If less than backoffMs has passed since lastMqttTry, return (do NOT block).
  //   Otherwise remember the time, call mqttConnect().
  //     success -> print "MQTT: connected", reset backoffMs to BACKOFF_START_MS, reconnects++
  //     failure -> print mqttStateText(mqtt.state()), double backoffMs (max BACKOFF_MAX_MS)
  //                and add a little jitter, e.g. + (millis() % 500), so 40 teams do not all
  //                retry at the same instant after the router reboots.
  // (mqttConnect() prints the result, the timing, the heap and the TLS error.)
  if ((millis() - lastMqttTry) < backoffMs) {
    return;
  }
  lastMqttTry = millis();
  if (mqttConnect()) {
    backoffMs = BACKOFF_START_MS;
    reconnects++;
  }
  else {
    backoffMs = min(2 * backoffMs, BACKOFF_MAX_MS) + (millis() % 500);
    Serial.printf("MQTT: next attempt in %lu ms\n", (unsigned long)backoffMs);
  }
}

// snprintf onto the end of buf; false once the text (with its NUL) no longer fits.
__attribute__((format(printf, 4, 5)))
bool appendf(char *buf, size_t size, size_t &used, const char *fmt, ...) {
  if (used >= size) return false;
  va_list ap;
  va_start(ap, fmt);
  const int n = vsnprintf(buf + used, size - used, fmt, ap);
  va_end(ap);
  used = (n < 0) ? size : used + (size_t)n;
  return used < size;
}

// Build one JSON message and publish it. Returns true if PubSubClient accepted it.
// event: "heartbeat", "item_detected", "classification_complete", "item_removed" or "manual".
bool publishTelemetry(const char *event) {
  if (!mqtt.connected()) return false;

  // TODO 6 (part 2): format the JSON payload into buf with snprintf, e.g.
  //   {"seq":42,"temp_c":23.41,"press_hpa":1012.60,"pot_pct":37,"rssi":-61,"uptime_s":420}
  //   (temp and press are already strings; use readPotPercent(), WiFi.RSSI(), millis()/1000,
  //    and ++seqNo). Then publish it to TOPIC_TELEMETRY, NOT retained, and return the result.
  // The longest message is 277 bytes (seq, uptime, distance and RSSI at their widest,
  // "classification_complete", NOT_READY with ESP_ERR_INVALID_VERSION); PubSubClient's
  // 512-byte buffer must also hold the topic and a 7-byte header: 301 bytes in all. A message
  // that does not fit buf is logged and not sent.
  char buf[384];
  size_t used = 0;

  appendf(
      buf,
      sizeof(buf),
      used,
      "{"
      "\"seq\":%lu,"
      "\"distance_cm\":%.2f,"
      "\"item_detected\":%s,"
      "\"led_on\":%s,"
      "\"classification\":\"%s\","
      "\"trash_probability\":%.4f,"
      "\"rssi\":%d,"
      "\"uptime_s\":%lu,"
      "\"event\":\"%s\"",
      (unsigned long)++seqNo,
      telemetryDistanceCm,
      telemetryItemDetected ? "true" : "false",
      telemetryLedOn ? "true" : "false",
      telemetryClassification,
      telemetryTrashProbability,
      WiFi.RSSI(),
      (unsigned long)(millis() / 1000),
      event
  );
  if (telemetryClassifyError != nullptr) {
    appendf(buf, sizeof(buf), used, ",\"classify_error\":\"%s\"", telemetryClassifyError);
  }
  if (telemetryClassifyErrorDetail != nullptr) {
    appendf(buf, sizeof(buf), used, ",\"classify_error_detail\":\"%s\"", telemetryClassifyErrorDetail);
  }
  if (!appendf(buf, sizeof(buf), used, "}")) {
    Serial.printf("MQTT: %s telemetry is %u bytes, over the %u-byte buffer; not sent\n", event,
                  (unsigned)used, (unsigned)sizeof(buf));
    return false;
  }

  if (mqtt.publish(TOPIC_TELEMETRY.c_str(), buf, false)) {

      Serial.printf(
          "PUB %s %s\n",
          TOPIC_TELEMETRY.c_str(),
          buf
      );

      // Lab 6: digitally sign the telemetry.
      if (eccSigning) {

          char sigHex[129];

          if (signPayload(buf, sigHex)) {

              char sigMsg[200];

              snprintf(
                  sigMsg,
                  sizeof(sigMsg),
                  "{\"seq\":%lu,\"alg\":\"ES256\",\"sig\":\"%s\"}",
                  (unsigned long)seqNo,
                  sigHex
              );

              if (mqtt.publish(TOPIC_SIG.c_str(), sigMsg, false)) {

                  sigOk++;

                  Serial.printf(
                      "SIG: published signature for seq %lu\n",
                      (unsigned long)seqNo
                  );

              }
              else {
                  sigFail++;
                  Serial.println("SIG: MQTT signature publish failed");
              }

          }
          else {
              sigFail++;
              Serial.println("SIG: ATECC608A signing failed");
          }
      }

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

    if (publishTelemetry(eventName)) {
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
  Serial.println("Commands: HELP | STATUS | PUB | PUBKEY | PROVISION | FORGET");
}

void printStatus() {
  Serial.print("Team "); Serial.print(TEAM_ID); Serial.print("  client id "); Serial.println(clientId);
  printCredentials();
  Serial.print("  Wi-Fi: "); Serial.println(WiFi.status() == WL_CONNECTED ? "connected" : "down");
  Serial.print("  MQTT : "); Serial.println(mqttStateText(mqtt.state()));
  Serial.print("  published ok/failed: "); Serial.print(pubOk); Serial.print("/"); Serial.print(pubFail);
  Serial.print("  reconnects: "); Serial.println(reconnects);
  Serial.print("  period: "); Serial.print(PERIOD_MS); Serial.println(" ms");
  Serial.println();
  Serial.println("=== Secure Element Status ===");

  Serial.print("ATECC608A detected: ");
  Serial.println(secureElementDetected ? "YES" : "NO");

  Serial.print("ATECC608A provisioned: ");
  Serial.println(secureElementProvisioned ? "YES" : "NO");

  if (secureElementInfo && secureElementInfo->present) {

      Serial.print("ATECC608A variant: ");
      Serial.println(secureElementInfo->variant);

      Serial.print("ATECC608A address: 0x");
      Serial.println(secureElementInfo->i2c_addr, HEX);
  }

  Serial.print("ATECC signing: ");
  Serial.println(eccSigning ? "ENABLED" : "DISABLED");

  Serial.print("  Signatures successful/failed: ");
  Serial.print(sigOk);
  Serial.print("/");
  Serial.println(sigFail);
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
    if (publishTelemetry("manual")) pubOk++; else pubFail++;
    return;
  }
  if (line == "FORGET") { goOfflineCleanly(); forgetCredentials(); Serial.println("Rebooting..."); ESP.restart(); return; }
  if (line == "PROVISION") { goOfflineCleanly(); runProvisioning(); Serial.println("Rebooting..."); ESP.restart(); return; }
  if (line == "PUBKEY") {

      if (!eccSigning) {
          Serial.println("ERR ATECC608A signing unavailable");
          return;
      }

      char hex[129];

      toHex(devicePubKey, 64, hex);

      Serial.println(hex);

      return;
  }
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
 * otherwise never be rejoined. Retry every 10 s while the STA side is on:
 * WIFI_STA after a join, WIFI_AP_STA in the access point fallback. */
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

    /* STA only. WIFI_AP_STA here would also start the driver's soft AP with
     * its stored or default configuration (an open "ESP_XXXXXX" network when
     * nothing is stored), which nobody asked for and which costs heap. The
     * fallback below adds the AP side when it is wanted. */
    WiFi.mode(WIFI_STA);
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

/* Until the next reboot. WIFI_AP_STA keeps the STA side configured, so
 * wifiKeepAlive() keeps retrying the hotspot every 10 s; each retry scans
 * all channels, and joining a hotspot on another channel moves the access
 * point there too (one radio). */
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

// Servo motor control
#if SMARTBIN_SERVO_ENABLE
Servo smartbinServo;

bool s_servoReady = false;
bool s_servoActive = false;
uint32_t s_servoReturnAt = 0;
#endif

constexpr uint32_t kSensorIntervalMs = 100;
constexpr uint32_t kLedSettleMs = 300;
constexpr uint32_t kRemovalIntervalMs = 300;

uint32_t s_lastSensorCheck = 0;
uint32_t s_stateStart = 0;
uint32_t s_lastRemovalCheck = 0;

int s_detectionCount = 0;

// Detecting the same item 2 times to prevent false trigger by debouncing technique
constexpr int kRequiredDetections = 2;

// Initialize servo motor
void servoInit()
{
#if SMARTBIN_SERVO_ENABLE

    smartbinServo.setPeriodHertz(50);

    smartbinServo.attach(
        SMARTBIN_PIN_SERVO,
        500,
        2400
    );

    smartbinServo.write(SMARTBIN_SERVO_CENTER);

    s_servoReady = true;
    s_servoActive = false;

    Serial.println("servo: initialized at center position");

#endif
}

// Move servo based on classification
void servoSortItem(bool isTrash)
{
#if SMARTBIN_SERVO_ENABLE

    if (!s_servoReady) {
        return;
    }

    if (s_servoActive) {
        return;
    }

    if (isTrash) {

        Serial.println("servo: sorting TRASH - turning LEFT");

        smartbinServo.write(SMARTBIN_SERVO_LEFT);

    }
    else {

        Serial.println("servo: sorting RECYCLABLE - turning RIGHT");

        smartbinServo.write(SMARTBIN_SERVO_RIGHT);

    }

    s_servoActive = true;

    s_servoReturnAt = millis() + SMARTBIN_SERVO_HOLD_MS;

#endif
}


// Return servo to center without blocking loop()
void servoUpdate()
{
#if SMARTBIN_SERVO_ENABLE

    if (!s_servoActive) {
        return;
    }

    if ((int32_t)(millis() - s_servoReturnAt) >= 0) {

        smartbinServo.write(SMARTBIN_SERVO_CENTER);

        s_servoActive = false;

        Serial.println("servo: returned to center");

    }

#endif
}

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

                telemetryClassifyError = nullptr;
                telemetryClassifyErrorDetail = nullptr;

                // Activate servo based on AI classification
                servoSortItem(result.trash);

                Serial.printf(
                    "SORTING: %s\n",
                    result.trash ? "LEFT (TRASH)" : "RIGHT (RECYCLABLE)"
                );

                Serial.printf(
                    "RESULT: %s (probability: %.4f)\n",
                    telemetryClassification,
                    telemetryTrashProbability
                );
            }
            else {
                telemetryClassification = "unknown";
                telemetryTrashProbability = 0.0f;
                telemetryClassifyErrorDetail = nullptr;

                switch (error) {
                    case ClassifyError::None:
                        break;

                    case ClassifyError::NotReady:
                        Serial.println("classifier: NOT READY - initialization failed");
                        telemetryClassifyError = "NOT_READY";
                        telemetryClassifyErrorDetail = classifierStatus().error;
                        break;

                    case ClassifyError::CameraError:
                        Serial.println("classifier: CAMERA ERROR");
                        telemetryClassifyError = "CAMERA_ERROR";
                        break;

                    case ClassifyError::NoFrame:
                        Serial.println("classifier: NO FRESH FRAME");
                        telemetryClassifyError = "NO_FRAME";
                        break;

                    case ClassifyError::Failed:
                        Serial.println("classifier: PROCESSING FAILED");
                        telemetryClassifyError = "FAILED";
                        break;
                }
            }

#else
            Serial.println("classifier: disabled");
            telemetryClassifyError = "DISABLED";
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
                telemetryClassifyError = nullptr;
                telemetryClassifyErrorDetail = nullptr;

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

    iotStartSerial("Lab 6: Harden It");

    iotInitI2C();

    // NEW: Read-only ATECC608A identification and configuration check
    Serial.println();
    Serial.println("=== ATECC608A Security Probe ===");

    seProbe();

    secureElementInfo = &seInfo();

    if (secureElementInfo->present) {

        secureElementDetected = true;

        Serial.println("ATECC608A detected.");

        Serial.print("I2C Address: 0x");
        Serial.println(secureElementInfo->i2c_addr, HEX);

        Serial.print("Variant: ");
        Serial.println(secureElementInfo->variant);

        secureElementProvisioned =
            secureElementInfo->config_locked &&
            secureElementInfo->data_locked;

        if (secureElementProvisioned) {
            Serial.println("ATECC608A configuration and data zones are locked.");
        }
        else {
            Serial.println(
                "ATECC608A NOT PROVISIONED — ask a TA (do not lock it yourself)"
            );
        }
    }
    else {
        Serial.println("ATECC608A not detected.");
    }

    iotInitSPI();

    initSecureElement();

    // Initialize LED, Ultrasonic sensor and Servo
    ledInit();
    ultrasonicStart();

    #if SMARTBIN_SERVO_ENABLE
    servoInit();
    #else
    Serial.println("servo: disabled");
    #endif

    /* Hold the camera's CS high before the SPI pins come alive. */
    pinMode(SMARTBIN_PIN_CAM_CS, OUTPUT);
    digitalWrite(SMARTBIN_PIN_CAM_CS, HIGH);
    SPI.begin(SMARTBIN_PIN_SPI_SCLK, SMARTBIN_PIN_SPI_MISO, SMARTBIN_PIN_SPI_MOSI, -1);
    Wire.begin(SMARTBIN_PIN_I2C_SDA, SMARTBIN_PIN_I2C_SCL, SMARTBIN_I2C_FREQ_HZ);

#if SMARTBIN_SE_ENABLE

    seProbe(); /* before the capture task starts using the I2C bus */

    const SeInfo &info = seInfo();

    if (info.present &&
        info.config_locked &&
        info.data_locked) {

        eccSigning = seSigningInit();

        if (eccSigning) {
            Serial.println("ATECC608A: signing initialized");
        }
    }
    else {
        Serial.println(
            "ATECC608A NOT PROVISIONED — ask a TA (do not lock it yourself)"
        );
    }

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

    /* Last, so that WiFi, MQTT's buffers, mDNS and HTTP already have their
     * memory; it takes its own only if SMARTBIN_CLASSIFIER_HEAP_RESERVE stays
     * free for the MQTT connection, WiFi and any stream viewers. */
#if SMARTBIN_CLASSIFIER_ENABLE
    classifierStart();
#else
    Serial.println("classifier: not built in (SMARTBIN_CLASSIFIER_ENABLE=0)");
#endif
#if SMARTBIN_HTTP_ENABLE
    if (http) {
        Serial.printf("ready: http://%s.local/ or http://%s/\n", SMARTBIN_HOSTNAME,
                      (WiFi.isConnected() ? WiFi.localIP() : WiFi.softAPIP()).toString().c_str());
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

    // Update servo position without blocking
    servoUpdate();

    updateSmartBin();

    pollConsole();

    wifiKeepAlive();

    maintainMqtt();

    mqtt.loop();

    static uint32_t lastPub = 0;

    if (millis() - lastPub >= PERIOD_MS) {
        lastPub = millis();

        if (mqtt.connected()) {
            if (publishTelemetry("heartbeat")) {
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
