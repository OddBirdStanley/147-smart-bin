/*
 * Host tests for the pure-C parts of firmware/main (no ESP-IDF needed):
 * MJPEG part headers, the /capture head, JPEG marker check, status JSON
 * and the fps meter. Run with firmware/test_host/run.sh.
 *
 * argv[1] (optional): directory where sample JSON documents are written,
 * so run.sh can check them with a real JSON parser.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fps_meter.h"
#include "mjpeg_fmt.h"
#include "status_json.h"

static int g_failures;
static int g_checks;

#define CHECK(cond)                                                         \
    do {                                                                    \
        g_checks++;                                                         \
        if (!(cond)) {                                                      \
            g_failures++;                                                   \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
                    #cond);                                                 \
        }                                                                   \
    } while (0)

#define CHECK_STR(got, want)                                                \
    do {                                                                    \
        g_checks++;                                                         \
        if (strcmp((got), (want)) != 0) {                                   \
            g_failures++;                                                   \
            fprintf(stderr, "%s:%d: string mismatch\n  got:  %s\n  want: %s\n", \
                    __FILE__, __LINE__, (got), (want));                     \
        }                                                                   \
    } while (0)

static const char *g_json_dir;

static void save_json(const char *name, const char *doc)
{
    if (g_json_dir == NULL) {
        return;
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.json", g_json_dir, name);
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        perror(path);
        g_failures++;
        return;
    }
    fputs(doc, f);
    fclose(f);
}

static void test_fmt_u64(void)
{
    char b[21];
    CHECK(fmt_u64(b, 0) == 1);
    CHECK_STR(b, "0");
    CHECK(fmt_u64(b, 1234567890123ULL) == 13);
    CHECK_STR(b, "1234567890123");
    CHECK(fmt_u64(b, UINT64_MAX) == 20);
    CHECK_STR(b, "18446744073709551615");
}

static void test_part_header(void)
{
    char b[MJPEG_HEAD_MAX];
    int n = mjpeg_part_header(b, sizeof(b), 7100, 42, 123456789);
    const char *want =
        "--smartbinframe\r\n"
        "Content-Type: image/jpeg\r\n"
        "Content-Length: 7100\r\n"
        "X-Frame-Seq: 42\r\n"
        "X-Timestamp-Us: 123456789\r\n"
        "\r\n";
    CHECK_STR(b, want);
    CHECK(n == (int)strlen(want));

    /* Largest values still fit MJPEG_HEAD_MAX. */
    n = mjpeg_part_header(b, sizeof(b), (size_t)UINT32_MAX, UINT32_MAX, INT64_MAX);
    CHECK(n > 0);
    CHECK(strstr(b, "X-Timestamp-Us: 9223372036854775807\r\n") != NULL);

    /* Negative timestamps are clamped to 0. */
    n = mjpeg_part_header(b, sizeof(b), 1, 1, -5);
    CHECK(n > 0 && strstr(b, "X-Timestamp-Us: 0\r\n") != NULL);

    /* Too small a buffer is an error, never a truncated header. */
    CHECK(mjpeg_part_header(b, 20, 7100, 42, 1) == -1);
    CHECK(mjpeg_part_header(b, (size_t)strlen(want), 7100, 42, 123456789) == -1);
    CHECK(mjpeg_part_header(b, (size_t)strlen(want) + 1, 7100, 42, 123456789) == (int)strlen(want));
    CHECK(mjpeg_part_header(NULL, 10, 1, 1, 1) == -1);
}

static void test_stream_head(void)
{
    CHECK_STR(MJPEG_STREAM_RESPONSE_HEAD,
              "HTTP/1.1 200 OK\r\n"
              "Content-Type: multipart/x-mixed-replace; boundary=smartbinframe\r\n"
              "Cache-Control: no-store\r\n"
              "Connection: close\r\n"
              "\r\n");
    CHECK_STR(MJPEG_PART_TRAILER, "\r\n");
    CHECK_STR(MJPEG_STREAM_END, "--smartbinframe--\r\n");
}

static void test_capture_head(void)
{
    char b[MJPEG_HEAD_MAX];
    int n = capture_response_head(b, sizeof(b), 6813, 7, 99);
    const char *want =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: image/jpeg\r\n"
        "Content-Length: 6813\r\n"
        "Cache-Control: no-store\r\n"
        "X-Frame-Seq: 7\r\n"
        "X-Timestamp-Us: 99\r\n"
        "\r\n";
    CHECK_STR(b, want);
    CHECK(n == (int)strlen(want));
    n = capture_response_head(b, sizeof(b), (size_t)UINT32_MAX, UINT32_MAX, INT64_MAX);
    CHECK(n > 0);
    CHECK(capture_response_head(b, 16, 1, 1, 1) == -1);
}

static void test_jpeg_check(void)
{
    const uint8_t ok[] = {0xFF, 0xD8, 0x00, 0x11, 0xFF, 0xD9};
    const uint8_t bad_soi[] = {0xFF, 0xD7, 0x00, 0xFF, 0xD9};
    const uint8_t bad_eoi[] = {0xFF, 0xD8, 0x00, 0xFF, 0xD9, 0x00};
    const uint8_t tiny[] = {0xFF, 0xD8, 0xD9};
    CHECK(jpeg_looks_complete(ok, sizeof(ok)));
    CHECK(!jpeg_looks_complete(bad_soi, sizeof(bad_soi)));
    CHECK(!jpeg_looks_complete(bad_eoi, sizeof(bad_eoi)));
    CHECK(!jpeg_looks_complete(tiny, sizeof(tiny)));
    CHECK(!jpeg_looks_complete(NULL, 10));
}

static status_snapshot_t sample_snapshot(void)
{
    status_snapshot_t s;
    memset(&s, 0, sizeof(s));
    s.name = "smartbin";
    s.fw_version = "0.1.0";
    s.idf_version = "v5.5.6";
    s.chip = "esp32";
    s.uptime_s = 123;
    s.free_heap = 123456;
    s.min_free_heap = 100000;
    s.largest_free_block = 90112;
    s.wifi_mode = "sta";
    s.ssid = "home";
    s.ip = "192.168.1.50";
    s.rssi_valid = true;
    s.rssi = -61;
    s.cam_model = "Test pattern";
    s.cam_ok = true;
    s.cam_error = NULL;
    s.width = 320;
    s.height = 240;
    s.fps_x10 = 98;
    s.frames = 1234;
    s.dropped = 0;
    s.last_frame_bytes = 7100;
    s.frame_buf_bytes = 65536;
    s.frame_buf_psram = false;
    s.clients = 1;
    s.max_clients = 2;
    s.se_enabled = true;
    s.se_present = true;
    s.se_i2c_addr = 0x35;
    const uint8_t rev[4] = {0x00, 0x00, 0x60, 0x02};
    const uint8_t ser[9] = {0x01, 0x23, 0xAB, 0xCD, 0xEF, 0x01, 0x02, 0x03, 0xEE};
    memcpy(s.se_revision, rev, sizeof(rev));
    memcpy(s.se_serial, ser, sizeof(ser));
    s.se_config_locked = true;
    s.se_data_locked = true;
    s.se_variant = "TNGTLS";
    return s;
}

static void test_status_full(void)
{
    char b[STATUS_JSON_MAX];
    status_snapshot_t s = sample_snapshot();
    int n = status_json_format(b, sizeof(b), &s);
    const char *want =
        "{\"device\":{\"name\":\"smartbin\",\"fw_version\":\"0.1.0\",\"idf_version\":\"v5.5.6\","
        "\"chip\":\"esp32\",\"uptime_s\":123,\"free_heap\":123456,\"min_free_heap\":100000,"
        "\"largest_free_block\":90112},"
        "\"wifi\":{\"mode\":\"sta\",\"ssid\":\"home\",\"ip\":\"192.168.1.50\",\"rssi\":-61},"
        "\"camera\":{\"model\":\"Test pattern\",\"ok\":true,\"error\":null,\"width\":320,"
        "\"height\":240,\"fps\":9.8,\"frames\":1234,\"dropped\":0,\"last_frame_bytes\":7100,"
        "\"frame_buf_bytes\":65536,\"frame_buf_psram\":false},"
        "\"stream\":{\"clients\":1,\"max_clients\":2},"
        "\"se\":{\"enabled\":true,\"present\":true,\"i2c_addr\":\"0x35\",\"revision\":\"00006002\","
        "\"serial\":\"0123ABCDEF010203EE\",\"config_locked\":true,\"data_locked\":true,"
        "\"variant\":\"TNGTLS\"}}";
    CHECK_STR(b, want);
    CHECK(n == (int)strlen(want));
    save_json("full", b);

    /* Exact fit and one byte short. */
    char *tight = malloc((size_t)n + 1);
    CHECK(tight != NULL);
    if (tight != NULL) {
        CHECK(status_json_format(tight, (size_t)n + 1, &s) == n);
        CHECK(status_json_format(tight, (size_t)n, &s) == -1);
        free(tight);
    }
    CHECK(status_json_format(b, 0, &s) == -1);
    CHECK(status_json_format(b, sizeof(b), NULL) == -1);
}

static void test_status_ap_error_no_se(void)
{
    char b[STATUS_JSON_MAX];
    status_snapshot_t s = sample_snapshot();
    s.wifi_mode = "ap";
    s.ssid = "smartbin-A1B2";
    s.ip = "192.168.4.1";
    s.rssi_valid = false;
    s.cam_ok = false;
    s.cam_error = "ESP_ERR_NOT_FOUND";
    s.fps_x10 = 0;
    s.se_enabled = false;
    int n = status_json_format(b, sizeof(b), &s);
    CHECK(n > 0);
    CHECK(strstr(b, "\"wifi\":{\"mode\":\"ap\",\"ssid\":\"smartbin-A1B2\",\"ip\":\"192.168.4.1\",\"rssi\":null}") != NULL);
    CHECK(strstr(b, "\"ok\":false,\"error\":\"ESP_ERR_NOT_FOUND\"") != NULL);
    CHECK(strstr(b, "\"fps\":0.0,") != NULL);
    CHECK(strstr(b, ",\"se\":{\"enabled\":false}}") != NULL);
    save_json("ap_error_no_se", b);

    s.se_enabled = true;
    s.se_present = false;
    n = status_json_format(b, sizeof(b), &s);
    CHECK(n > 0);
    CHECK(strstr(b, "\"se\":{\"enabled\":true,\"present\":false,\"i2c_addr\":null,") != NULL);
    save_json("se_absent", b);
}

static void test_status_escaping(void)
{
    char b[STATUS_JSON_MAX];
    status_snapshot_t s = sample_snapshot();
    s.ssid = "a\"b\\c\nd\x01" "e\x7f";
    s.cam_error = "tab\there";
    s.ip = NULL;
    int n = status_json_format(b, sizeof(b), &s);
    CHECK(n > 0);
    CHECK(strstr(b, "\"ssid\":\"a\\\"b\\\\c\\nd\\u0001e\\u007f\"") != NULL);
    CHECK(strstr(b, "\"error\":\"tab\\there\"") != NULL);
    CHECK(strstr(b, "\"ip\":null") != NULL);
    save_json("escaping", b);

    /* Worst case: a 32-byte SSID of control bytes, long strings elsewhere. */
    char ssid[33];
    memset(ssid, 0x01, 32);
    ssid[32] = '\0';
    s.ssid = ssid;
    s.cam_error = "ESP_ERR_INVALID_RESPONSE";
    s.cam_model = "Arducam Mini 2MP Plus (OV2640) with a long name for testing";
    s.uptime_s = UINT32_MAX;
    s.free_heap = UINT32_MAX;
    s.min_free_heap = UINT32_MAX;
    s.largest_free_block = UINT32_MAX;
    s.frames = UINT32_MAX;
    s.dropped = UINT32_MAX;
    s.fps_x10 = UINT32_MAX;
    s.last_frame_bytes = UINT32_MAX;
    s.frame_buf_bytes = UINT32_MAX;
    s.rssi = -2147483647 - 1;
    s.se_variant = "unprovisioned";
    n = status_json_format(b, sizeof(b), &s);
    CHECK(n > 0);
    CHECK(n < STATUS_JSON_MAX - 256); /* comfortable headroom */
    save_json("worst_case", b);
}

static void test_fps_meter(void)
{
    fps_meter_t m;
    fps_meter_reset(&m);
    CHECK(fps_meter_x10(&m, 1000000, 3000000) == 0);

    fps_meter_add(&m, 1000000);
    CHECK(fps_meter_x10(&m, 1000000, 3000000) == 0); /* one frame: no rate */

    /* Steady 10 fps for 10 s; read right after a frame. */
    fps_meter_reset(&m);
    int64_t t = 0;
    for (int i = 0; i < 100; i++) {
        t = (int64_t)i * 100000;
        fps_meter_add(&m, t);
    }
    uint32_t f = fps_meter_x10(&m, t, 3000000);
    CHECK(f >= 97 && f <= 100);
    /* ... and half an interval later. */
    f = fps_meter_x10(&m, t + 50000, 3000000);
    CHECK(f >= 96 && f <= 100);

    /* Stops: reads 0 once the window holds fewer than two frames. */
    CHECK(fps_meter_x10(&m, t + 3000000, 3000000) == 0);
    CHECK(fps_meter_x10(&m, t + 2950000, 3000000) == 0 ||
          fps_meter_x10(&m, t + 2950000, 3000000) < 10);

    /* 30 fps overflows the 64-slot ring within the window; still about 30. */
    fps_meter_reset(&m);
    for (int i = 0; i < 300; i++) {
        t = (int64_t)i * 33333;
        fps_meter_add(&m, t);
    }
    f = fps_meter_x10(&m, t, 3000000);
    CHECK(f >= 295 && f <= 301);

    /* Timestamp slightly ahead of "now" does not divide by zero. */
    fps_meter_reset(&m);
    fps_meter_add(&m, 1000);
    fps_meter_add(&m, 1000);
    CHECK(fps_meter_x10(&m, 1000, 3000000) == 0);
    fps_meter_add(&m, 2000);
    CHECK(fps_meter_x10(&m, 1500, 3000000) > 0);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        g_json_dir = argv[1];
    }
    test_fmt_u64();
    test_part_header();
    test_stream_head();
    test_capture_head();
    test_jpeg_check();
    test_status_full();
    test_status_ap_error_no_se();
    test_status_escaping();
    test_fps_meter();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
