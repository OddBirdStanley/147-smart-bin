/*
 * http.cpp - the HTTP API (docs/API.md) on lwIP sockets.
 *
 * loop() accepts each connection and answers /, /capture, /api/status and
 * POST /api/classify itself, then closes it. A classification blocks loop()
 * for its whole run (the model takes a while), so other requests wait in the
 * listen backlog meanwhile; the stream tasks and the capture task have a
 * higher priority than loop() and keep going. /stream gets a task of its own
 * per viewer, up to SMARTBIN_STREAM_MAX_CLIENTS, so an open stream never
 * blocks the other endpoints and no second port is needed.
 *
 * Why not a server library: Arduino's WebServer serves one client at a time,
 * so a stream would block everything else, and the esp_http_server in this
 * core (ESP-IDF 4.4) cannot hand a request over to another task.
 *
 * Responses are written raw, never chunked, and every connection closes after
 * its response. Every send has a deadline (SMARTBIN_SEND_TIMEOUT_S per frame
 * or response), so a stalled client is dropped and never holds a frame
 * buffer for long.
 */
#include <Arduino.h>
#include <WiFi.h>
#include <errno.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <lwip/sockets.h>
#include <string.h>

#include "classifier.h"
#include "config.h"
#include "frames.h"
#include "http.h"
#include "se.h"
#include "status_json.h"

/* www/index.html, embedded by board_build.embed_files. */
extern const uint8_t kIndexStart[] asm("_binary_www_index_html_start");
extern const uint8_t kIndexEnd[] asm("_binary_www_index_html_end");

namespace {

static_assert(SMARTBIN_STREAM_MAX_CLIENTS >= 1 && SMARTBIN_STREAM_MAX_CLIENTS <= 8,
              "SMARTBIN_STREAM_MAX_CLIENTS must be 1-8 (lwIP has 16 sockets in this core)");

constexpr int kPort = 80;
constexpr uint32_t kSendTimeoutMs = SMARTBIN_SEND_TIMEOUT_S * 1000;
constexpr uint32_t kRequestTimeoutMs = 5000; /* for the whole request head */
constexpr size_t kRequestMax = 4096; /* request head bytes read before giving up */
constexpr uint32_t kStreamStack = 4096;
constexpr char k503[] = "503 Service Unavailable";
constexpr char k405[] = "405 Method Not Allowed";
constexpr char kNoStore[] = "Cache-Control: no-store\r\n";

int s_listen = -1;
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
unsigned s_streams;

bool expired(uint32_t deadline)
{
    return (int32_t)(millis() - deadline) > 0;
}

/* Write all of data before the deadline. Each send() itself blocks for at
 * most SO_SNDTIMEO, set in httpPoll(). */
bool sendAll(int fd, const void *data, size_t len, uint32_t deadline)
{
    const char *p = (const char *)data;
    while (len > 0) {
        if (expired(deadline)) {
            return false;
        }
        const int n = send(fd, p, len, 0);
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

/* A whole response with a known length; headers are extra lines, each
 * ending in \r\n. */
bool respond(int fd, const char *status, const char *type, const char *headers,
             const void *body, size_t len)
{
    const uint32_t deadline = millis() + kSendTimeoutMs;
    char head[320];
    const int n = snprintf(head, sizeof(head),
                           "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n%s"
                           "Connection: close\r\n\r\n",
                           status, type, (unsigned)len, headers);
    return n > 0 && (size_t)n < sizeof(head) && sendAll(fd, head, (size_t)n, deadline) &&
           sendAll(fd, body, len, deadline);
}

/* The 503 bodies are exact strings with no newline: the viewer matches them. */
void text(int fd, const char *status, const char *body, const char *headers = kNoStore)
{
    respond(fd, status, "text/plain", headers, body, strlen(body));
}

/*
 * Read the request head up to its blank line and keep its first line. The
 * whole head must be read: closing a socket with unread data makes lwIP send
 * a reset, which can cut off the response. loop() waits here, so a client
 * that trickles bytes holds up the other requests for at most about
 * kRequestTimeoutMs plus one SO_RCVTIMEO.
 */
bool readRequest(int fd, char *line, size_t cap)
{
    const uint32_t deadline = millis() + kRequestTimeoutMs;
    size_t used = 0;
    size_t total = 0;
    int match = 0; /* how much of "\r\n\r\n" has been seen */
    bool in_line = true;
    char chunk[128];
    while (total < kRequestMax && !expired(deadline)) {
        const int n = recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            return false; /* closed, or nothing for SO_RCVTIMEO */
        }
        total += (size_t)n;
        for (int i = 0; i < n; i++) {
            const char ch = chunk[i];
            if (in_line && (ch == '\r' || ch == '\n')) {
                in_line = false;
            } else if (in_line && used + 1 < cap) {
                line[used++] = ch;
            }
            match = (ch == "\r\n\r\n"[match]) ? match + 1 : (ch == '\r') ? 1 : 0;
            if (match == 4) {
                line[used] = '\0';
                return true;
            }
        }
    }
    return false;
}

unsigned streamCount()
{
    portENTER_CRITICAL(&s_mux);
    const unsigned n = s_streams;
    portEXIT_CRITICAL(&s_mux);
    return n;
}

/* The peer closed the connection (or it broke), seen without blocking. */
bool clientGone(int fd)
{
    char c;
    const int r = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    return r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK);
}

void streamTask(void *arg)
{
    const int fd = (int)(intptr_t)arg;
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)); /* no Nagle delay per part */

    static const char kHead[] = "HTTP/1.1 200 OK\r\n"
                                "Content-Type: multipart/x-mixed-replace; boundary=smartbinframe\r\n"
                                "Cache-Control: no-store\r\n"
                                "Connection: close\r\n\r\n";
    static const char kEnd[] = "--smartbinframe--\r\n";
    const char *why = "send failed or client too slow";
    uint32_t last = 0;
    uint32_t sent = 0;
    bool ok = sendAll(fd, kHead, sizeof(kHead) - 1, millis() + kSendTimeoutMs);
    while (ok) {
        Frame f;
        if (!frameWait(last, 1000, f)) {
            if (cameraInError()) {
                sendAll(fd, kEnd, sizeof(kEnd) - 1, millis() + 1000);
                why = "camera error";
                break;
            }
            if (clientGone(fd)) {
                why = "client closed";
                break;
            }
            continue;
        }
        char part[192];
        const int n = snprintf(part, sizeof(part),
                               "--smartbinframe\r\nContent-Type: image/jpeg\r\n"
                               "Content-Length: %u\r\nX-Frame-Seq: %lu\r\nX-Timestamp-Us: %llu\r\n\r\n",
                               (unsigned)f.len, (unsigned long)f.seq, (unsigned long long)f.ts_us);
        const uint32_t deadline = millis() + kSendTimeoutMs;
        ok = sendAll(fd, part, (size_t)n, deadline) && sendAll(fd, f.data, f.len, deadline) &&
             sendAll(fd, "\r\n", 2, deadline);
        last = f.seq;
        frameRelease(f);
        sent += ok ? 1 : 0;
    }
    Serial.printf("http: stream ended after %lu frames (%s); stream task stack: %u of %u bytes "
                  "never used\n",
                  (unsigned long)sent, why, (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                  (unsigned)kStreamStack);
    close(fd);
    portENTER_CRITICAL(&s_mux);
    s_streams--;
    portEXIT_CRITICAL(&s_mux);
    vTaskDelete(nullptr);
}

/* true when a stream task took the connection over. */
bool startStream(int fd)
{
    if (cameraInError()) {
        text(fd, k503, "camera error");
        return false;
    }
    portENTER_CRITICAL(&s_mux);
    const bool room = s_streams < SMARTBIN_STREAM_MAX_CLIENTS;
    if (room) {
        s_streams++;
    }
    portEXIT_CRITICAL(&s_mux);
    if (!room) {
        text(fd, k503, "viewer limit reached", "Cache-Control: no-store\r\nRetry-After: 2\r\n");
        return false;
    }
    if (xTaskCreate(streamTask, "stream", kStreamStack, (void *)(intptr_t)fd, 2, nullptr) != pdPASS) {
        portENTER_CRITICAL(&s_mux);
        s_streams--;
        portEXIT_CRITICAL(&s_mux);
        text(fd, "500 Internal Server Error", "out of memory");
        return false;
    }
    Serial.printf("http: stream viewer %u of %d connected\n", streamCount(),
                  SMARTBIN_STREAM_MAX_CLIENTS);
    return true;
}

void capture(int fd)
{
    if (cameraInError()) {
        text(fd, k503, "camera error");
        return;
    }
    Frame f;
    if (!frameWait(0, 0, f)) {
        text(fd, k503, "no frame yet");
        return;
    }
    char headers[128];
    snprintf(headers, sizeof(headers), "%sX-Frame-Seq: %lu\r\nX-Timestamp-Us: %llu\r\n", kNoStore,
             (unsigned long)f.seq, (unsigned long long)f.ts_us);
    respond(fd, "200 OK", "image/jpeg", headers, f.data, f.len);
    frameRelease(f);
}

void status(int fd)
{
    StatusDoc d = {};
    d.name = SMARTBIN_HOSTNAME;
    d.fw_version = SMARTBIN_FW_VERSION;
    d.idf_version = esp_get_idf_version();
    d.chip = CONFIG_IDF_TARGET;
    d.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    d.free_heap = esp_get_free_heap_size();
    d.min_free_heap = esp_get_minimum_free_heap_size();
    d.largest_free_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    /* The fallback runs WIFI_AP_STA, so "ap" means serving the access point
     * without a hotspot connection. */
    const bool ap = !WiFi.isConnected() && (WiFi.getMode() & WIFI_MODE_AP);
    const String ssid = ap ? WiFi.softAPSSID() : String(SMARTBIN_WIFI_STA_SSID);
    const String ip = (ap ? WiFi.softAPIP() : WiFi.localIP()).toString();
    d.wifi_mode = ap ? "ap" : "sta";
    d.ssid = ssid.c_str();
    d.ip = ip.c_str();
    d.rssi_valid = !ap && WiFi.isConnected();
    d.rssi = d.rssi_valid ? WiFi.RSSI() : 0;

    d.cam = cameraStatus();
    d.clients = streamCount();
    d.max_clients = SMARTBIN_STREAM_MAX_CLIENTS;
#if SMARTBIN_SE_ENABLE
    d.se_enabled = true;
    d.se = seInfo();
#endif
#if SMARTBIN_CLASSIFIER_ENABLE
    d.cls = classifierStatus();
#endif

    static char body[kStatusJsonMax]; /* loop() is the only caller */
    const int n = statusJson(body, sizeof(body), d);
    if (n < 0) {
        text(fd, "500 Internal Server Error", "status too large");
    } else {
        respond(fd, "200 OK", "application/json", kNoStore, body, (size_t)n);
    }
}

#if SMARTBIN_CLASSIFIER_ENABLE
void classifyRequest(int fd, int64_t start_us)
{
    ClassifyResult r;
    switch (classify(start_us, r)) {
    case ClassifyError::NotReady:
        text(fd, k503, "classifier error");
        return;
    case ClassifyError::CameraError:
        text(fd, k503, "camera error");
        return;
    case ClassifyError::NoFrame:
        text(fd, k503, "no frame yet");
        return;
    case ClassifyError::Failed:
        text(fd, "500 Internal Server Error", "classify failed");
        return;
    case ClassifyError::None:
        break;
    }
    char body[kClassifyJsonMax];
    const int n = classifyJson(body, sizeof(body), r);
    if (n < 0) {
        text(fd, "500 Internal Server Error", "classify failed");
    } else {
        respond(fd, "200 OK", "application/json", kNoStore, body, (size_t)n);
    }
}
#endif

void handle(int fd)
{
#if SMARTBIN_CLASSIFIER_ENABLE
    const int64_t start_us = esp_timer_get_time(); /* for timing_ms.total */
#endif
    char line[160]; /* "GET /path?query HTTP/1.1"; longer targets are cut off */
    if (!readRequest(fd, line, sizeof(line))) {
        close(fd);
        return;
    }
    /* Split "METHOD /path?query HTTP/1.1" into the method and the path. */
    char *path = strchr(line, ' ');
    if (path != nullptr) {
        *path++ = '\0';
        path[strcspn(path, " ?")] = '\0';
    }
    const bool get = path != nullptr && strcmp(line, "GET") == 0;

    if (path != nullptr && strcmp(path, "/api/classify") == 0) {
#if SMARTBIN_CLASSIFIER_ENABLE
        if (strcmp(line, "POST") == 0) {
            classifyRequest(fd, start_us);
        } else {
            text(fd, k405, "method not allowed", "Cache-Control: no-store\r\nAllow: POST\r\n");
        }
#else
        text(fd, "404 Not Found", "not found");
#endif
    } else if (!get) {
        text(fd, k405, "method not allowed", "Cache-Control: no-store\r\nAllow: GET\r\n");
    } else if (strcmp(path, "/") == 0) {
        respond(fd, "200 OK", "text/html; charset=utf-8", "Cache-Control: no-cache\r\n", kIndexStart,
                (size_t)(kIndexEnd - kIndexStart));
    } else if (strcmp(path, "/stream") == 0) {
        if (startStream(fd)) {
            return;
        }
    } else if (strcmp(path, "/capture") == 0) {
        capture(fd);
    } else if (strcmp(path, "/api/status") == 0) {
        status(fd);
    } else {
        text(fd, "404 Not Found", "not found");
    }
    close(fd);
}

} // namespace

bool httpStart()
{
    s_listen = socket(AF_INET, SOCK_STREAM, 0);
    const int one = 1;
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kPort);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s_listen < 0 || setsockopt(s_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
        bind(s_listen, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(s_listen, 4) != 0) {
        Serial.printf("http: cannot listen on port %d (errno %d)\n", kPort, errno);
        if (s_listen >= 0) {
            close(s_listen);
        }
        s_listen = -1;
        return false;
    }
    Serial.printf("http: port %d, up to %d stream viewers, send timeout %d s\n", kPort,
                  SMARTBIN_STREAM_MAX_CLIENTS, SMARTBIN_SEND_TIMEOUT_S);
    return true;
}

void httpPoll(uint32_t wait_ms)
{
    if (s_listen < 0) {
        delay(wait_ms);
        return;
    }
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(s_listen, &ready);
    timeval wait = { (time_t)(wait_ms / 1000), (suseconds_t)(wait_ms % 1000 * 1000) };
    if (select(s_listen + 1, &ready, nullptr, nullptr, &wait) <= 0) {
        return;
    }
    const int fd = accept(s_listen, nullptr, nullptr);
    if (fd < 0) {
        return;
    }
    /* Bound every blocking recv and send on this connection. */
    const timeval rcv = { 1, 0 };
    const timeval snd = { SMARTBIN_SEND_TIMEOUT_S, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv, sizeof(rcv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
    handle(fd);
}
