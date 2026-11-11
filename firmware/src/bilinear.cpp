/*
 * bilinear.cpp - see bilinear.h. Must be built with -ffp-contract=off: a
 * fused multiply-add would round differently from TensorFlow's kernel.
 */
#include "config.h"

#if SMARTBIN_CLASSIFIER_ENABLE

#include "bilinear.h"

#include <math.h>
#include <string.h>

namespace {

size_t align4(size_t n)
{
    return (n + 3) & ~(size_t)3;
}

/* TF's HalfPixelScaler and compute_interpolation_weights. */
void axis(BilinearAxis *a, int in, int out)
{
    const float scale = (float)in / (float)out;
    for (int i = 0; i < out; i++) {
        const float src = ((float)i + 0.5f) * scale - 0.5f;
        const float lo = floorf(src);
        const int hi = (int)ceilf(src);
        a[i].lo = (uint16_t)(lo > 0.0f ? (int)lo : 0);
        a[i].hi = (uint16_t)(hi < in - 1 ? hi : in - 1);
        a[i].frac = src - lo;
    }
}

int8_t quantize(const Bilinear &b, float v)
{
    float q = rintf(v / b.scale + (float)b.zero_point); /* numpy's rint: half to even */
    q = q < -128.0f ? -128.0f : q > 127.0f ? 127.0f : q;
    return (int8_t)q;
}

bool complete(const Bilinear &b, int y)
{
    const int r = y % kBilinearRing;
    return b.owner[r] == y && b.filled[r] == 2 * b.out_w;
}

/* TF's compute_lerp for one output row, from the lo and hi source rows. */
void writeRow(Bilinear &b, int oy)
{
    const uint8_t *top = b.rows + (size_t)(b.ys[oy].lo % kBilinearRing) * b.out_w * 6;
    const uint8_t *bot = b.rows + (size_t)(b.ys[oy].hi % kBilinearRing) * b.out_w * 6;
    const float fy = b.ys[oy].frac;
    int8_t *o = b.out + (size_t)oy * b.out_w * 3;
    for (int ox = 0; ox < b.out_w; ox++) {
        const float fx = b.xs[ox].frac;
        for (int c = 0; c < 3; c++) {
            const float tl = top[ox * 6 + c], tr = top[ox * 6 + 3 + c];
            const float bl = bot[ox * 6 + c], br = bot[ox * 6 + 3 + c];
            const float t = tl + (tr - tl) * fx;
            const float u = bl + (br - bl) * fx;
            *o++ = quantize(b, t + (u - t) * fy);
        }
    }
}

} // namespace

size_t bilinearWorkBytes(int out_w, int out_h)
{
    return align4(sizeof(BilinearAxis) * (size_t)(out_w + out_h)) +
           align4((size_t)kBilinearRing * out_w * 6) + align4(sizeof(int16_t) * kBilinearRing) +
           align4(sizeof(uint16_t) * kBilinearRing);
}

bool bilinearBegin(Bilinear &b, void *work, size_t work_bytes, int in_w, int in_h, int out_w, int out_h,
                   float scale, int zero_point, int8_t *out)
{
    if (in_w < 1 || in_h < 1 || in_w > 4096 || in_h > 4096 || out_w < 1 || out_h < 1 || out_w > 1024 ||
        out_h > 1024 || !(scale > 0.0f) || work == nullptr || out == nullptr ||
        work_bytes < bilinearWorkBytes(out_w, out_h)) {
        return false;
    }
    uint8_t *p = (uint8_t *)work;
    b.in_w = in_w;
    b.in_h = in_h;
    b.out_w = out_w;
    b.out_h = out_h;
    b.scale = scale;
    b.zero_point = zero_point;
    b.out = out;
    b.xs = (BilinearAxis *)p;
    b.ys = b.xs + out_w;
    p += align4(sizeof(BilinearAxis) * (size_t)(out_w + out_h));
    b.rows = p;
    p += align4((size_t)kBilinearRing * out_w * 6);
    b.owner = (int16_t *)p;
    p += align4(sizeof(int16_t) * kBilinearRing);
    b.filled = (uint16_t *)p;
    axis(b.xs, in_w, out_w);
    axis(b.ys, in_h, out_h);
    for (int r = 0; r < kBilinearRing; r++) {
        b.owner[r] = -1;
        b.filled[r] = 0;
    }
    b.next_oy = 0;
    return true;
}

bool bilinearBlock(Bilinear &b, int x, int y, int w, int h, const uint8_t *rgb)
{
    if (x < 0 || y < 0 || w < 1 || h < 1 || x + w > b.in_w || y + h > b.in_h || rgb == nullptr) {
        return false;
    }
    for (int sy = y; sy < y + h; sy++, rgb += (size_t)w * 3) {
        /* Rows below the next output row's top row are no longer needed. */
        const int live = b.next_oy < b.out_h ? b.ys[b.next_oy].lo : b.in_h;
        if (sy < live) {
            continue;
        }
        bool needed = false; /* by any output row still to write */
        for (int oy = b.next_oy; oy < b.out_h && b.ys[oy].lo <= sy && !needed; oy++) {
            needed = b.ys[oy].lo == sy || b.ys[oy].hi == sy;
        }
        if (!needed) {
            continue;
        }
        const int r = sy % kBilinearRing;
        if (b.owner[r] != sy) {
            if (b.owner[r] >= live) {
                return false; /* the ring is full of rows still needed */
            }
            b.owner[r] = (int16_t)sy;
            b.filled[r] = 0;
        }
        uint8_t *row = b.rows + (size_t)r * b.out_w * 6;
        for (int ox = 0; ox < b.out_w; ox++) {
            const BilinearAxis &a = b.xs[ox];
            if (a.lo >= x + w) {
                break; /* lo and hi only grow with ox */
            }
            if (a.lo >= x) {
                memcpy(row + ox * 6, rgb + (a.lo - x) * 3, 3);
                b.filled[r]++;
            }
            if (a.hi >= x && a.hi < x + w) {
                memcpy(row + ox * 6 + 3, rgb + (a.hi - x) * 3, 3);
                b.filled[r]++;
            }
        }
    }
    while (b.next_oy < b.out_h && complete(b, b.ys[b.next_oy].lo) && complete(b, b.ys[b.next_oy].hi)) {
        writeRow(b, b.next_oy++);
    }
    return true;
}

bool bilinearDone(const Bilinear &b)
{
    return b.next_oy == b.out_h;
}

#endif /* SMARTBIN_CLASSIFIER_ENABLE */
