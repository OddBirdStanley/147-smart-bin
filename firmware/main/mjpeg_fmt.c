/*
 * mjpeg_fmt.c - see mjpeg_fmt.h. Pure C, also built by firmware/test_host.
 */
#include "mjpeg_fmt.h"

#include <stdio.h>

int fmt_u64(char *out, uint64_t v)
{
    char tmp[21];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0u);
    for (int i = 0; i < n; i++) {
        out[i] = tmp[n - 1 - i];
    }
    out[n] = '\0';
    return n;
}

static int finish(int n, size_t cap)
{
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}

int mjpeg_part_header(char *buf, size_t cap, size_t jpeg_len, uint32_t seq, int64_t ts_us)
{
    char len_s[21], seq_s[21], ts_s[21];
    if (buf == NULL || cap == 0) {
        return -1;
    }
    fmt_u64(len_s, (uint64_t)jpeg_len);
    fmt_u64(seq_s, (uint64_t)seq);
    fmt_u64(ts_s, ts_us < 0 ? 0u : (uint64_t)ts_us);
    int n = snprintf(buf, cap,
                     "--" MJPEG_BOUNDARY "\r\n"
                     "Content-Type: image/jpeg\r\n"
                     "Content-Length: %s\r\n"
                     "X-Frame-Seq: %s\r\n"
                     "X-Timestamp-Us: %s\r\n"
                     "\r\n",
                     len_s, seq_s, ts_s);
    return finish(n, cap);
}

int capture_response_head(char *buf, size_t cap, size_t jpeg_len, uint32_t seq, int64_t ts_us)
{
    char len_s[21], seq_s[21], ts_s[21];
    if (buf == NULL || cap == 0) {
        return -1;
    }
    fmt_u64(len_s, (uint64_t)jpeg_len);
    fmt_u64(seq_s, (uint64_t)seq);
    fmt_u64(ts_s, ts_us < 0 ? 0u : (uint64_t)ts_us);
    int n = snprintf(buf, cap,
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: image/jpeg\r\n"
                     "Content-Length: %s\r\n"
                     "Cache-Control: no-store\r\n"
                     "X-Frame-Seq: %s\r\n"
                     "X-Timestamp-Us: %s\r\n"
                     "\r\n",
                     len_s, seq_s, ts_s);
    return finish(n, cap);
}

bool jpeg_looks_complete(const uint8_t *buf, size_t len)
{
    if (buf == NULL || len < 4) {
        return false;
    }
    return buf[0] == 0xFF && buf[1] == 0xD8 && buf[len - 2] == 0xFF && buf[len - 1] == 0xD9;
}
