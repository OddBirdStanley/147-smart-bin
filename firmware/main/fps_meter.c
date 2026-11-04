/*
 * fps_meter.c - see fps_meter.h. Pure C, also built by firmware/test_host.
 */
#include "fps_meter.h"

#include <string.h>

void fps_meter_reset(fps_meter_t *m)
{
    memset(m, 0, sizeof(*m));
}

void fps_meter_add(fps_meter_t *m, int64_t ts_us)
{
    m->ts[m->head] = ts_us;
    m->head = (m->head + 1u) % FPS_METER_SLOTS;
    if (m->count < FPS_METER_SLOTS) {
        m->count++;
    }
}

uint32_t fps_meter_x10(const fps_meter_t *m, int64_t now_us, int64_t window_us)
{
    unsigned n = 0;
    int64_t oldest = 0;
    int64_t newest = 0;

    /* Walk from the newest entry back while entries are inside the window. */
    for (unsigned i = 0; i < m->count; i++) {
        unsigned idx = (m->head + FPS_METER_SLOTS - 1u - i) % FPS_METER_SLOTS;
        int64_t t = m->ts[idx];
        if (now_us - t >= window_us) {
            break;
        }
        if (n == 0) {
            newest = t;
        }
        oldest = t;
        n++;
    }
    if (n < 2) {
        return 0;
    }
    int64_t span = now_us - oldest;
    if (span < newest - oldest) {
        span = newest - oldest; /* a timestamp slightly ahead of now_us */
    }
    if (span <= 0) {
        return 0;
    }
    uint64_t x10 = ((uint64_t)(n - 1u) * 10000000u + (uint64_t)span / 2u) / (uint64_t)span;
    return x10 > UINT32_MAX ? UINT32_MAX : (uint32_t)x10;
}
