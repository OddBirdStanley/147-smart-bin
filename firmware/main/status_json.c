/*
 * status_json.c - see status_json.h. Pure C, also built by firmware/test_host.
 */
#include "status_json.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} jw_t;

static void jw_raw(jw_t *w, const char *s)
{
    size_t n = strlen(s);
    if (w->overflow || w->len + n >= w->cap) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}

static void jw_fmt(jw_t *w, const char *fmt, ...)
{
    if (w->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(w->buf + w->len, w->cap - w->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= w->cap - w->len) {
        w->overflow = true;
        return;
    }
    w->len += (size_t)n;
}

/* JSON string literal, or null for NULL. Bytes >= 0x80 pass through. */
static void jw_str(jw_t *w, const char *s)
{
    if (s == NULL) {
        jw_raw(w, "null");
        return;
    }
    jw_raw(w, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        char esc[8];
        switch (*p) {
        case '"':  jw_raw(w, "\\\""); break;
        case '\\': jw_raw(w, "\\\\"); break;
        case '\b': jw_raw(w, "\\b"); break;
        case '\f': jw_raw(w, "\\f"); break;
        case '\n': jw_raw(w, "\\n"); break;
        case '\r': jw_raw(w, "\\r"); break;
        case '\t': jw_raw(w, "\\t"); break;
        default:
            if (*p < 0x20 || *p == 0x7F) {
                snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)*p);
                jw_raw(w, esc);
            } else {
                esc[0] = (char)*p;
                esc[1] = '\0';
                jw_raw(w, esc);
            }
            break;
        }
    }
    jw_raw(w, "\"");
}

static void jw_bool(jw_t *w, bool b)
{
    jw_raw(w, b ? "true" : "false");
}

/* Upper-case hex string with no separators, as in docs/API.md. */
static void jw_hex(jw_t *w, const uint8_t *b, size_t n)
{
    static const char digits[] = "0123456789ABCDEF";
    char two[3] = {0};
    jw_raw(w, "\"");
    for (size_t i = 0; i < n; i++) {
        two[0] = digits[b[i] >> 4];
        two[1] = digits[b[i] & 0x0F];
        jw_raw(w, two);
    }
    jw_raw(w, "\"");
}

int status_json_format(char *buf, size_t cap, const status_snapshot_t *s)
{
    if (buf == NULL || cap == 0 || s == NULL) {
        return -1;
    }
    jw_t w = { .buf = buf, .cap = cap, .len = 0, .overflow = false };
    buf[0] = '\0';

    jw_raw(&w, "{\"device\":{\"name\":");
    jw_str(&w, s->name);
    jw_raw(&w, ",\"fw_version\":");
    jw_str(&w, s->fw_version);
    jw_raw(&w, ",\"idf_version\":");
    jw_str(&w, s->idf_version);
    jw_raw(&w, ",\"chip\":");
    jw_str(&w, s->chip);
    jw_fmt(&w, ",\"uptime_s\":%lu,\"free_heap\":%lu,\"min_free_heap\":%lu,"
           "\"largest_free_block\":%lu}",
           (unsigned long)s->uptime_s, (unsigned long)s->free_heap,
           (unsigned long)s->min_free_heap, (unsigned long)s->largest_free_block);

    jw_raw(&w, ",\"wifi\":{\"mode\":");
    jw_str(&w, s->wifi_mode);
    jw_raw(&w, ",\"ssid\":");
    jw_str(&w, s->ssid);
    jw_raw(&w, ",\"ip\":");
    jw_str(&w, s->ip);
    if (s->rssi_valid) {
        jw_fmt(&w, ",\"rssi\":%d}", s->rssi);
    } else {
        jw_raw(&w, ",\"rssi\":null}");
    }

    jw_raw(&w, ",\"camera\":{\"model\":");
    jw_str(&w, s->cam_model);
    jw_raw(&w, ",\"ok\":");
    jw_bool(&w, s->cam_ok);
    jw_raw(&w, ",\"error\":");
    jw_str(&w, s->cam_error);
    jw_fmt(&w, ",\"width\":%u,\"height\":%u,\"fps\":%lu.%lu,\"frames\":%lu,\"dropped\":%lu,"
           "\"last_frame_bytes\":%lu,\"frame_buf_bytes\":%lu,\"frame_buf_psram\":",
           (unsigned)s->width, (unsigned)s->height,
           (unsigned long)(s->fps_x10 / 10u), (unsigned long)(s->fps_x10 % 10u),
           (unsigned long)s->frames, (unsigned long)s->dropped,
           (unsigned long)s->last_frame_bytes, (unsigned long)s->frame_buf_bytes);
    jw_bool(&w, s->frame_buf_psram);
    jw_raw(&w, "}");

    jw_fmt(&w, ",\"stream\":{\"clients\":%u,\"max_clients\":%u}",
           s->clients, s->max_clients);

    if (!s->se_enabled) {
        jw_raw(&w, ",\"se\":{\"enabled\":false}");
    } else if (!s->se_present) {
        /* Keep the keys so the viewer sees a stable shape. */
        jw_raw(&w, ",\"se\":{\"enabled\":true,\"present\":false,\"i2c_addr\":null,"
               "\"revision\":null,\"serial\":null,\"config_locked\":null,"
               "\"data_locked\":null,\"variant\":null}");
    } else {
        jw_fmt(&w, ",\"se\":{\"enabled\":true,\"present\":true,\"i2c_addr\":\"0x%02X\",\"revision\":",
               (unsigned)s->se_i2c_addr);
        jw_hex(&w, s->se_revision, sizeof(s->se_revision));
        jw_raw(&w, ",\"serial\":");
        jw_hex(&w, s->se_serial, sizeof(s->se_serial));
        jw_raw(&w, ",\"config_locked\":");
        jw_bool(&w, s->se_config_locked);
        jw_raw(&w, ",\"data_locked\":");
        jw_bool(&w, s->se_data_locked);
        jw_raw(&w, ",\"variant\":");
        jw_str(&w, s->se_variant);
        jw_raw(&w, "}");
    }
    jw_raw(&w, "}");

    if (w.overflow) {
        return -1;
    }
    return (int)w.len;
}
