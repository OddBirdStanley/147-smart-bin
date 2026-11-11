/*
 * Host tests for src/status_json.cpp. Run: test_host/run.py
 *
 * Checks exact output where it matters to the viewer, then writes each
 * /api/status document as one line to argv[1] and each POST /api/classify
 * body to argv[2]; run.py parses those with Python's json module and checks
 * the docs/API.md keys, so "valid JSON" is not judged by our own code.
 */
#include "status_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
static int g_checks;
static FILE *g_out;
static FILE *g_classify;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        g_checks++;                                                                      \
        if (!(cond)) {                                                                   \
            g_fail++;                                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                                \
    } while (0)

static StatusDoc base()
{
    StatusDoc d = {};
    d.name = "smartbin";
    d.fw_version = "0.2.0";
    d.idf_version = "v4.4.7-dirty";
    d.chip = "esp32";
    d.uptime_s = 123;
    d.free_heap = 123456;
    d.min_free_heap = 100000;
    d.largest_free_block = 65536;
    d.wifi_mode = "sta";
    d.ssid = "home";
    d.ip = "192.168.1.50";
    d.rssi_valid = true;
    d.rssi = -61;
    d.cam.model = "Arducam Mini 2MP Plus (OV2640)";
    d.cam.ok = true;
    d.cam.width = 320;
    d.cam.height = 240;
    d.cam.fps_x10 = 98;
    d.cam.frames = 1234;
    d.cam.last_frame_bytes = 7100;
    d.cam.frame_buf_bytes = 32768;
    d.clients = 1;
    d.max_clients = 2;
    return d;
}

/* Render, check it fits kStatusJsonMax, and hand the line to run.py. */
static int render(const StatusDoc &d, char *buf)
{
    const int n = statusJson(buf, kStatusJsonMax, d);
    CHECK(n > 0 && (size_t)n < kStatusJsonMax && strlen(buf) == (size_t)n);
    if (n > 0) {
        fprintf(g_out, "%s\n", buf);
    }
    return n;
}

static void test_default_build()
{
    char buf[kStatusJsonMax];
    render(base(), buf);
    CHECK(strstr(buf, "\"wifi\":{\"mode\":\"sta\",\"ssid\":\"home\",\"ip\":\"192.168.1.50\",\"rssi\":-61}"));
    CHECK(strstr(buf, "\"fps\":9.8,"));
    CHECK(strstr(buf, "\"error\":null,"));
    CHECK(strstr(buf, "\"stream\":{\"clients\":1,\"max_clients\":2}"));
    CHECK(strstr(buf, "\"se\":{\"enabled\":false},\"classifier\":{\"enabled\":false}}") != nullptr);
    CHECK(buf[strlen(buf) - 1] == '}');
}

static void test_ap_and_starting()
{
    StatusDoc d = base();
    d.wifi_mode = "ap";
    d.ssid = "smartbin-A1B2";
    d.ip = "192.168.4.1";
    d.rssi_valid = false;
    d.cam.ok = false;
    d.cam.error = "starting";
    d.cam.fps_x10 = 0;
    char buf[kStatusJsonMax];
    render(d, buf);
    CHECK(strstr(buf, "\"rssi\":null}"));
    CHECK(strstr(buf, "\"ok\":false,\"error\":\"starting\""));
    CHECK(strstr(buf, "\"fps\":0.0,"));

    d.ssid = nullptr;
    d.ip = nullptr;
    render(d, buf);
    CHECK(strstr(buf, "\"ssid\":null,\"ip\":null"));
}

static void test_se_shapes()
{
    char buf[kStatusJsonMax];
    StatusDoc d = base();
    d.se_enabled = true;
    render(d, buf);
    CHECK(strstr(buf, "\"se\":{\"enabled\":true,\"present\":false,\"i2c_addr\":null,"));

    d.se.present = true;
    d.se.i2c_addr = 0x35;
    const uint8_t rev[4] = { 0x00, 0x00, 0x60, 0x02 };
    const uint8_t sn[9] = { 0x01, 0x23, 0xAB, 0xCD, 0x11, 0x22, 0x33, 0x44, 0xEE };
    memcpy(d.se.revision, rev, 4);
    memcpy(d.se.serial, sn, 9);
    d.se.config_locked = true;
    d.se.data_locked = true;
    d.se.variant = "TNGTLS";
    render(d, buf);
    CHECK(strstr(buf, "\"i2c_addr\":\"0x35\",\"revision\":\"00006002\",\"serial\":\"0123ABCD11223344EE\","
                      "\"config_locked\":true,\"data_locked\":true,\"variant\":\"TNGTLS\"},"));
}

static void test_classifier_shapes()
{
    char buf[kStatusJsonMax];
    StatusDoc d = base();
    d.cls.enabled = true;
    d.cls.ready = true;
    d.cls.model_bytes = 306952;
    d.cls.arena_bytes = 104448;
    d.cls.arena_used_bytes = 101234;
    d.cls.runs = 7;
    render(d, buf);
    CHECK(strstr(buf, ",\"classifier\":{\"enabled\":true,\"ready\":true,\"error\":null,\"model_bytes\":306952,"
                      "\"arena_bytes\":104448,\"arena_used_bytes\":101234,\"runs\":7}}"));

    d.cls = ClassifierStatus{};
    d.cls.enabled = true;
    d.cls.error = "ESP_ERR_NO_MEM";
    d.cls.model_bytes = 306952;
    render(d, buf);
    CHECK(strstr(buf, ",\"classifier\":{\"enabled\":true,\"ready\":false,\"error\":\"ESP_ERR_NO_MEM\","
                      "\"model_bytes\":306952,\"arena_bytes\":0,\"arena_used_bytes\":0,\"runs\":0}}"));
}

static ClassifyResult classifyBase()
{
    ClassifyResult r = {};
    r.trash = true;
    r.trash_probability = 213 / 256.0f;
    r.threshold = 0.5f;
    r.seq = 1234;
    r.ts_us = 123456789;
    r.bytes = 7100;
    r.width = 320;
    r.height = 240;
    r.decode_ms = 95;
    r.invoke_ms = 420;
    r.total_ms = 530;
    return r;
}

static int renderClassify(const ClassifyResult &r, char *buf)
{
    const int n = classifyJson(buf, kClassifyJsonMax, r);
    CHECK(n > 0 && (size_t)n < kClassifyJsonMax && strlen(buf) == (size_t)n);
    if (n > 0) {
        fprintf(g_classify, "%s\n", buf);
    }
    return n;
}

static void test_classify_json()
{
    char buf[kClassifyJsonMax];
    ClassifyResult r = classifyBase();
    renderClassify(r, buf);
    CHECK(strcmp(buf, "{\"label\":\"trash\",\"trash_probability\":0.83203125,\"threshold\":0.5,"
                      "\"frame\":{\"seq\":1234,\"timestamp_us\":123456789,\"bytes\":7100,\"width\":320,"
                      "\"height\":240},\"timing_ms\":{\"decode\":95,\"invoke\":420,\"total\":530}}") == 0);

    r.trash = false;
    r.trash_probability = 0.0f;
    renderClassify(r, buf);
    CHECK(strstr(buf, "{\"label\":\"recyclable\",\"trash_probability\":0,\"threshold\":0.5,"));

    /* Every multiple of 1/256 is printed exactly. */
    for (int q = 0; q <= 256; q++) {
        r.trash_probability = q / 256.0f;
        const int n = classifyJson(buf, sizeof(buf), r);
        double back = -1.0;
        CHECK(n > 0 && sscanf(strstr(buf, "\"trash_probability\":") + 20, "%lf", &back) == 1 &&
              back == q / 256.0);
    }

    /* The largest body fits. */
    r = classifyBase();
    r.trash = false;
    r.trash_probability = 127 / 256.0f; /* "recyclable" and 0.49609375: the longest */
    r.seq = r.bytes = r.decode_ms = r.invoke_ms = r.total_ms = 0xFFFFFFFFu;
    r.ts_us = INT64_MIN;
    r.width = r.height = 0xFFFF;
    const int n = renderClassify(r, buf);
    CHECK(n > 0 && n < 300); /* headroom left in kClassifyJsonMax */

    CHECK(classifyJson(buf, (size_t)n + 1, r) == n);
    CHECK(classifyJson(buf, (size_t)n, r) == -1);
    CHECK(classifyJson(buf, 0, r) == -1);
    CHECK(classifyJson(nullptr, 100, r) == -1);
}

static void test_escaping()
{
    char buf[kStatusJsonMax];
    StatusDoc d = base();
    d.ssid = "a\"b\\c\x01\x1f\x7f\xc3\xa9";
    render(d, buf);
    CHECK(strstr(buf, "\"ssid\":\"a\\\"b\\\\c\\u0001\\u001f\\u007f\xc3\xa9\""));
}

/* The largest document the firmware can produce still fits. */
static void test_worst_case_fits()
{
    static char ctl[33];
    memset(ctl, 0x01, 32);
    StatusDoc d = base();
    d.name = "abcdefghijklmnopqrstuvwxyz01234"; /* 31, the build-time limit */
    d.idf_version = "v4.4.7-dirty-0123456789abcdef";
    d.ssid = ctl;
    d.ip = "255.255.255.255";
    d.uptime_s = d.free_heap = d.min_free_heap = d.largest_free_block = 0xFFFFFFFFu;
    d.rssi = -128;
    d.cam.error = "ESP_ERR_INVALID_RESPONSE";
    d.cam.fps_x10 = d.cam.frames = d.cam.dropped = d.cam.last_frame_bytes = d.cam.frame_buf_bytes = 0xFFFFFFFFu;
    d.cam.width = d.cam.height = 0xFFFF;
    d.clients = d.max_clients = 8;
    d.se_enabled = true;
    d.se.present = true;
    d.se.i2c_addr = 0x77;
    d.se.variant = "unprovisioned";
    d.cls.enabled = true;
    d.cls.error = "ESP_ERR_INVALID_VERSION";
    d.cls.model_bytes = d.cls.arena_bytes = d.cls.arena_used_bytes = d.cls.runs = 0xFFFFFFFFu;
    char buf[kStatusJsonMax];
    const int n = render(d, buf);
    CHECK(n > 0 && n < 1200); /* headroom left in kStatusJsonMax */
}

static void test_overflow()
{
    char buf[kStatusJsonMax];
    const StatusDoc d = base();
    const int n = statusJson(buf, sizeof(buf), d);
    CHECK(n > 0);
    char small[kStatusJsonMax];
    CHECK(statusJson(small, (size_t)n + 1, d) == n); /* exactly enough, with the NUL */
    CHECK(statusJson(small, (size_t)n, d) == -1);
    CHECK(statusJson(small, 10, d) == -1);
    CHECK(statusJson(small, 0, d) == -1);
    CHECK(statusJson(nullptr, 100, d) == -1);
}

int main(int argc, char **argv)
{
    if (argc != 3 || (g_out = fopen(argv[1], "w")) == nullptr || (g_classify = fopen(argv[2], "w")) == nullptr) {
        fprintf(stderr, "usage: %s STATUS.jsonl CLASSIFY.jsonl\n", argv[0]);
        return EXIT_FAILURE;
    }
    test_default_build();
    test_ap_and_starting();
    test_se_shapes();
    test_classifier_shapes();
    test_classify_json();
    test_escaping();
    test_worst_case_fits();
    test_overflow();
    fclose(g_out);
    fclose(g_classify);
    printf("status_json host tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
