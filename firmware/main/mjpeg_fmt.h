/*
 * mjpeg_fmt.h - wire formatting for /stream and /capture (docs/API.md).
 *
 * Pure C with no ESP-IDF dependency, so firmware/test_host can build and
 * test it with the host gcc.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MJPEG_BOUNDARY "smartbinframe"
#define MJPEG_CONTENT_TYPE "multipart/x-mixed-replace; boundary=" MJPEG_BOUNDARY

/*
 * Response head for /stream. The firmware writes it raw (no chunked
 * encoding); the body ends when the connection closes.
 */
#define MJPEG_STREAM_RESPONSE_HEAD            \
    "HTTP/1.1 200 OK\r\n"                     \
    "Content-Type: " MJPEG_CONTENT_TYPE "\r\n" \
    "Cache-Control: no-store\r\n"             \
    "Connection: close\r\n"                   \
    "\r\n"

/* Bytes that follow the JPEG data of every part. */
#define MJPEG_PART_TRAILER "\r\n"

/* Closing delimiter, sent best-effort when the firmware ends a stream. */
#define MJPEG_STREAM_END "--" MJPEG_BOUNDARY "--\r\n"

/* Enough for any part header or /capture head these functions produce. */
#define MJPEG_HEAD_MAX 224

/*
 * Write the part header (boundary line, part headers, blank line) for one
 * JPEG of jpeg_len bytes. Negative timestamps are written as 0.
 * Returns the length written (without NUL), or -1 if cap is too small.
 */
int mjpeg_part_header(char *buf, size_t cap, size_t jpeg_len, uint32_t seq, int64_t ts_us);

/*
 * Write the complete HTTP response head for /capture (status line,
 * headers, blank line). Same return convention as mjpeg_part_header().
 */
int capture_response_head(char *buf, size_t cap, size_t jpeg_len, uint32_t seq, int64_t ts_us);

/* True when buf[0..len) starts with FF D8 and ends with FF D9. */
bool jpeg_looks_complete(const uint8_t *buf, size_t len);

/*
 * Decimal text of v into out (at least 21 bytes). Returns the length.
 * Used instead of PRIu64 so the output does not depend on the libc's
 * printf flavour (newlib nano has no 64-bit conversions).
 */
int fmt_u64(char *out, uint64_t v);
