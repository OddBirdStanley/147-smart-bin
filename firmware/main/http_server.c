/*
 * http_server.c - docs/API.md on esp_http_server.
 *
 * How /stream avoids blocking the other endpoints: the /stream handler
 * does not stream. It claims one of CONFIG_SMARTBIN_STREAM_MAX_CLIENTS
 * stream worker tasks, hands the request over with
 * httpd_req_async_handler_begin() and returns at once. While the worker
 * owns the request, the server leaves that socket alone and keeps serving
 * /, /capture and /api/status on its own task. When the stream ends the
 * worker asks the server to close the session and calls
 * httpd_req_async_handler_complete().
 *
 * Wire format: /stream and /capture are written raw with httpd_send()
 * (no chunked encoding). /stream ends with the connection; /capture sends
 * Content-Length. Every send has a deadline
 * (CONFIG_SMARTBIN_STREAM_SEND_TIMEOUT_S per frame), so a stalled or
 * vanished client is dropped and never holds a frame buffer for long.
 */
#include "http_server.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "camera_task.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "frame_broker.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mjpeg_fmt.h"
#include "sdkconfig.h"
#include "status.h"
#include "status_json.h"

static const char *TAG = "http";

#define STREAM_WORKERS CONFIG_SMARTBIN_STREAM_MAX_CLIENTS
#define SEND_TIMEOUT_S CONFIG_SMARTBIN_STREAM_SEND_TIMEOUT_S
#define SEND_TIMEOUT_US ((int64_t)SEND_TIMEOUT_S * 1000000)
#define STREAM_WAIT_MS 1000          /* re-check camera and client this often when idle */
#define STREAM_WORKER_STACK 4096
#define STREAM_WORKER_PRIO 5
/* Stream sessions plus room for the page, status polls and an over-cap 503. */
#define HTTPD_SOCKETS (STREAM_WORKERS + 5)

/* esp_http_server keeps 3 sockets for itself (listen, control, spare). */
_Static_assert(HTTPD_SOCKETS + 3 <= CONFIG_LWIP_MAX_SOCKETS,
               "Raise CONFIG_LWIP_MAX_SOCKETS or lower CONFIG_SMARTBIN_STREAM_MAX_CLIENTS");
_Static_assert(STREAM_WORKERS <= FRAME_BROKER_MAX_READERS, "too many stream workers");

/* firmware/main/www/index.html, embedded with EMBED_TXTFILES (NUL appended). */
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

typedef struct {
    TaskHandle_t task;
    httpd_req_t *req; /* async copy, owned by the worker while busy */
    bool busy;
} stream_worker_t;

static httpd_handle_t s_server;
static SemaphoreHandle_t s_lock;
static stream_worker_t s_workers[STREAM_WORKERS];

/* ---- helpers ---------------------------------------------------------- */

static esp_err_t send_503(httpd_req_t *req, const char *body, bool retry_after)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (retry_after) {
        httpd_resp_set_hdr(req, "Retry-After", "2");
    }
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

/*
 * Write all of data, or give up at deadline_us. httpd_send() itself waits
 * at most send_wait_timeout (= SEND_TIMEOUT_S) for progress; the deadline
 * also catches a client that keeps the window barely open.
 */
static bool send_all(httpd_req_t *req, const void *data, size_t len, int64_t deadline_us)
{
    const char *p = data;
    while (len > 0) {
        if (esp_timer_get_time() > deadline_us) {
            return false;
        }
        int n = httpd_send(req, p, len);
        if (n <= 0) {
            return false; /* HTTPD_SOCK_ERR_TIMEOUT / _FAIL / _INVALID */
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

/* Peer closed the connection (or it broke), seen without blocking. */
static bool client_gone(int fd)
{
    char c;
    int r = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0) {
        return true;
    }
    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        return true;
    }
    return false;
}

static int claim_worker(void)
{
    int idx = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < STREAM_WORKERS; i++) {
        if (s_workers[i].task != NULL && !s_workers[i].busy) {
            s_workers[i].busy = true;
            idx = i;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    return idx;
}

static void release_worker(int idx)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_workers[idx].req = NULL;
    s_workers[idx].busy = false;
    xSemaphoreGive(s_lock);
}

unsigned http_server_stream_clients(void)
{
    if (s_lock == NULL) {
        return 0;
    }
    unsigned n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < STREAM_WORKERS; i++) {
        if (s_workers[i].busy) {
            n++;
        }
    }
    xSemaphoreGive(s_lock);
    return n;
}

/* ---- /stream ---------------------------------------------------------- */

static void stream_serve(httpd_req_t *req, int fd, unsigned idx)
{
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)); /* no Nagle delay per part */

    const char *why = "client closed";
    uint32_t last_seq = 0;
    uint32_t sent = 0;
    char head[MJPEG_HEAD_MAX];

    if (!send_all(req, MJPEG_STREAM_RESPONSE_HEAD, sizeof(MJPEG_STREAM_RESPONSE_HEAD) - 1,
                  esp_timer_get_time() + SEND_TIMEOUT_US)) {
        ESP_LOGW(TAG, "stream %u: could not send the response head", idx);
        return;
    }
    ESP_LOGI(TAG, "stream %u: client connected (fd %d)", idx, fd);

    for (;;) {
        frame_ref_t f;
        if (!frame_broker_wait_newer(last_seq, idx, STREAM_WAIT_MS, &f)) {
            if (camera_in_error()) {
                send_all(req, MJPEG_STREAM_END, sizeof(MJPEG_STREAM_END) - 1,
                         esp_timer_get_time() + 1000000);
                why = "camera error";
                break;
            }
            if (client_gone(fd)) {
                break;
            }
            continue;
        }
        int n = mjpeg_part_header(head, sizeof(head), f.len, f.seq, f.ts_us);
        int64_t deadline = esp_timer_get_time() + SEND_TIMEOUT_US;
        bool ok = n > 0 &&
                  send_all(req, head, (size_t)n, deadline) &&
                  send_all(req, f.data, f.len, deadline) &&
                  send_all(req, MJPEG_PART_TRAILER, sizeof(MJPEG_PART_TRAILER) - 1, deadline);
        last_seq = f.seq;
        frame_broker_release(&f);
        if (!ok) {
            why = "send failed or client too slow";
            break;
        }
        sent++;
    }
    ESP_LOGI(TAG, "stream %u: ended after %lu frames (%s); worker stack: %u of %d bytes never used",
             idx, (unsigned long)sent, why, (unsigned)uxTaskGetStackHighWaterMark(NULL),
             STREAM_WORKER_STACK);
}

static void stream_worker(void *arg)
{
    const unsigned idx = (unsigned)(uintptr_t)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        httpd_req_t *req = s_workers[idx].req;
        if (req == NULL) {
            continue;
        }
        httpd_handle_t hd = req->handle;
        int fd = httpd_req_to_sockfd(req);

        stream_serve(req, fd, idx);

        /*
         * The response has no length, so the connection must close. Queue
         * the close first (it runs on the server task), then hand the
         * session back.
         */
        if (httpd_sess_trigger_close(hd, fd) != ESP_OK) {
            ESP_LOGW(TAG, "stream %u: could not queue the session close", idx);
        }
        if (httpd_req_async_handler_complete(req) != ESP_OK) {
            ESP_LOGW(TAG, "stream %u: async complete failed", idx);
        }
        release_worker((int)idx);
    }
}

static esp_err_t stream_handler(httpd_req_t *req)
{
    if (camera_in_error()) {
        return send_503(req, "camera error", false);
    }
    int idx = claim_worker();
    if (idx < 0) {
        return send_503(req, "viewer limit reached", true);
    }
    httpd_req_t *copy = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &copy);
    if (err != ESP_OK) {
        release_worker(idx);
        ESP_LOGE(TAG, "async begin: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_FAIL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_workers[idx].req = copy;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_workers[idx].task);
    return ESP_OK;
}

/* ---- /capture --------------------------------------------------------- */

static esp_err_t capture_handler(httpd_req_t *req)
{
    if (camera_in_error()) {
        return send_503(req, "camera error", false);
    }
    frame_ref_t f;
    if (!frame_broker_get_latest(&f)) {
        return send_503(req, "no frame yet", false);
    }
    char head[MJPEG_HEAD_MAX];
    int n = capture_response_head(head, sizeof(head), f.len, f.seq, f.ts_us);
    int64_t deadline = esp_timer_get_time() + SEND_TIMEOUT_US;
    bool ok = n > 0 &&
              send_all(req, head, (size_t)n, deadline) &&
              send_all(req, f.data, f.len, deadline);
    frame_broker_release(&f);
    return ok ? ESP_OK : ESP_FAIL; /* ESP_FAIL closes the session */
}

/* ---- /api/status ------------------------------------------------------ */

static esp_err_t status_handler(httpd_req_t *req)
{
    char *buf = malloc(STATUS_JSON_MAX);
    if (buf == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_FAIL;
    }
    int n = status_build_json(buf, STATUS_JSON_MAX);
    if (n < 0) {
        free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "status too large");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, buf, n);
    free(buf);
    return err;
}

/* ---- / ---------------------------------------------------------------- */

static esp_err_t index_handler(httpd_req_t *req)
{
    size_t len = (size_t)(index_html_end - index_html_start);
    if (len > 0) {
        len--; /* the NUL that EMBED_TXTFILES appends */
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, index_html_start, (ssize_t)len);
}

/* ---- start ------------------------------------------------------------ */

esp_err_t http_server_start(void)
{
    if (s_server != NULL) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    int workers = 0;
    for (int i = 0; i < STREAM_WORKERS; i++) {
        char name[20];
        snprintf(name, sizeof(name), "stream%d", i);
        if (xTaskCreate(stream_worker, name, STREAM_WORKER_STACK, (void *)(uintptr_t)i,
                        STREAM_WORKER_PRIO, &s_workers[i].task) != pdPASS) {
            s_workers[i].task = NULL;
            ESP_LOGE(TAG, "cannot start stream worker %d (out of memory)", i);
        } else {
            workers++;
        }
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = HTTP_SERVER_PORT;
    cfg.max_open_sockets = HTTPD_SOCKETS;
    cfg.lru_purge_enable = true;       /* idle keep-alive sockets make room; stream sessions are exempt */
    cfg.send_wait_timeout = SEND_TIMEOUT_S;
    cfg.recv_wait_timeout = 5;
    cfg.stack_size = 6144;
    cfg.max_uri_handlers = 8;

    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET, .handler = index_handler },
        { .uri = "/stream",     .method = HTTP_GET, .handler = stream_handler },
        { .uri = "/capture",    .method = HTTP_GET, .handler = capture_handler },
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(s_server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    ESP_LOGI(TAG, "listening on port %d, %d stream workers, %d sockets, send timeout %d s",
             HTTP_SERVER_PORT, workers, HTTPD_SOCKETS, SEND_TIMEOUT_S);
    return ESP_OK;
}
