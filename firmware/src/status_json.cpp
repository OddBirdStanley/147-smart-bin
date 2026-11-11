/*
 * status_json.cpp - see status_json.h. Built with snprintf so it needs no
 * JSON library and runs unchanged on the host.
 */
#include "status_json.h"

#include <stdarg.h>
#include <stdio.h>

namespace {

struct Writer {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;

    __attribute__((format(printf, 2, 3))) void fmt(const char *f, ...)
    {
        if (overflow) {
            return;
        }
        va_list ap;
        va_start(ap, f);
        const int n = vsnprintf(buf + len, cap - len, f, ap);
        va_end(ap);
        if (n < 0 || (size_t)n >= cap - len) {
            overflow = true;
            return;
        }
        len += (size_t)n;
    }

    /* A JSON string, or null for nullptr. Bytes >= 0x80 pass through. */
    void str(const char *s)
    {
        if (s == nullptr) {
            fmt("null");
            return;
        }
        fmt("\"");
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
            if (*p == '"' || *p == '\\') {
                fmt("\\%c", *p);
            } else if (*p < 0x20 || *p == 0x7F) {
                fmt("\\u%04x", *p);
            } else {
                fmt("%c", *p);
            }
        }
        fmt("\"");
    }

    /* Upper-case hex with no separators, as docs/API.md shows. */
    void hex(const uint8_t *b, size_t n)
    {
        fmt("\"");
        for (size_t i = 0; i < n; i++) {
            fmt("%02X", b[i]);
        }
        fmt("\"");
    }
};

const char *tf(bool b)
{
    return b ? "true" : "false";
}

} // namespace

int statusJson(char *buf, size_t cap, const StatusDoc &s)
{
    if (buf == nullptr || cap == 0) {
        return -1;
    }
    buf[0] = '\0';
    Writer w = { buf, cap, 0, false };

    w.fmt("{\"device\":{\"name\":");
    w.str(s.name);
    w.fmt(",\"fw_version\":");
    w.str(s.fw_version);
    w.fmt(",\"idf_version\":");
    w.str(s.idf_version);
    w.fmt(",\"chip\":");
    w.str(s.chip);
    w.fmt(",\"uptime_s\":%lu,\"free_heap\":%lu,\"min_free_heap\":%lu,\"largest_free_block\":%lu}",
          (unsigned long)s.uptime_s, (unsigned long)s.free_heap, (unsigned long)s.min_free_heap,
          (unsigned long)s.largest_free_block);

    w.fmt(",\"wifi\":{\"mode\":");
    w.str(s.wifi_mode);
    w.fmt(",\"ssid\":");
    w.str(s.ssid);
    w.fmt(",\"ip\":");
    w.str(s.ip);
    if (s.rssi_valid) {
        w.fmt(",\"rssi\":%d}", s.rssi);
    } else {
        w.fmt(",\"rssi\":null}");
    }

    const CameraStatus &c = s.cam;
    w.fmt(",\"camera\":{\"model\":");
    w.str(c.model);
    w.fmt(",\"ok\":%s,\"error\":", tf(c.ok));
    w.str(c.error);
    w.fmt(",\"width\":%u,\"height\":%u,\"fps\":%lu.%lu,\"frames\":%lu,\"dropped\":%lu,"
          "\"last_frame_bytes\":%lu,\"frame_buf_bytes\":%lu,\"frame_buf_psram\":%s}",
          (unsigned)c.width, (unsigned)c.height, (unsigned long)(c.fps_x10 / 10),
          (unsigned long)(c.fps_x10 % 10), (unsigned long)c.frames, (unsigned long)c.dropped,
          (unsigned long)c.last_frame_bytes, (unsigned long)c.frame_buf_bytes, tf(c.frame_buf_psram));

    w.fmt(",\"stream\":{\"clients\":%u,\"max_clients\":%u}", s.clients, s.max_clients);

    if (!s.se_enabled) {
        w.fmt(",\"se\":{\"enabled\":false}");
    } else if (!s.se.present) {
        /* Same keys as with a chip, so the viewer sees a stable shape. */
        w.fmt(",\"se\":{\"enabled\":true,\"present\":false,\"i2c_addr\":null,\"revision\":null,"
              "\"serial\":null,\"config_locked\":null,\"data_locked\":null,\"variant\":null}");
    } else {
        w.fmt(",\"se\":{\"enabled\":true,\"present\":true,\"i2c_addr\":\"0x%02X\",\"revision\":",
              (unsigned)s.se.i2c_addr);
        w.hex(s.se.revision, sizeof(s.se.revision));
        w.fmt(",\"serial\":");
        w.hex(s.se.serial, sizeof(s.se.serial));
        w.fmt(",\"config_locked\":%s,\"data_locked\":%s,\"variant\":", tf(s.se.config_locked),
              tf(s.se.data_locked));
        w.str(s.se.variant);
        w.fmt("}");
    }

    const ClassifierStatus &k = s.cls;
    if (!k.enabled) {
        w.fmt(",\"classifier\":{\"enabled\":false}");
    } else {
        w.fmt(",\"classifier\":{\"enabled\":true,\"ready\":%s,\"error\":", tf(k.ready));
        w.str(k.error);
        w.fmt(",\"model_bytes\":%lu,\"arena_bytes\":%lu,\"arena_used_bytes\":%lu,\"runs\":%lu}",
              (unsigned long)k.model_bytes, (unsigned long)k.arena_bytes, (unsigned long)k.arena_used_bytes,
              (unsigned long)k.runs);
    }
    w.fmt("}");
    return w.overflow ? -1 : (int)w.len;
}

int classifyJson(char *buf, size_t cap, const ClassifyResult &r)
{
    if (buf == nullptr || cap == 0) {
        return -1;
    }
    buf[0] = '\0';
    Writer w = { buf, cap, 0, false };
    /* %.8g prints a multiple of 1/256 exactly, e.g. 0.83203125. */
    w.fmt("{\"label\":\"%s\",\"trash_probability\":%.8g,\"threshold\":%.8g,", r.trash ? "trash" : "recyclable",
          (double)r.trash_probability, (double)r.threshold);
    w.fmt("\"frame\":{\"seq\":%lu,\"timestamp_us\":%lld,\"bytes\":%lu,\"width\":%u,\"height\":%u},",
          (unsigned long)r.seq, (long long)r.ts_us, (unsigned long)r.bytes, (unsigned)r.width, (unsigned)r.height);
    w.fmt("\"timing_ms\":{\"decode\":%lu,\"invoke\":%lu,\"total\":%lu}}", (unsigned long)r.decode_ms,
          (unsigned long)r.invoke_ms, (unsigned long)r.total_ms);
    return w.overflow ? -1 : (int)w.len;
}
