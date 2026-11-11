/*
 * bilinear.h - whole-frame bilinear resize to the model input, quantised to
 * int8, fed block by block as the JPEG decoder emits them. There is no
 * full-frame RGB buffer: only the source rows that the resize still needs are
 * kept, in a ring of kBilinearRing rows.
 *
 * The arithmetic is TensorFlow's tf.image.resize(method="bilinear",
 * antialias=False) on uint8 RGB (half-pixel centres, the formula of TF's CPU
 * ResizeBilinear kernel), then q = rint(v / scale + zero_point) clamped to
 * [-128, 127], as tinyML/train.py quantises with numpy. Everything is float32
 * with each multiply and add rounded on its own, so this file must be built
 * with -ffp-contract=off (platformio.ini and test_host/run.py do that).
 *
 * Blocks may come in any order and size as long as no two overlap and no more
 * than kBilinearRing consecutive source rows are in flight; a decoder that
 * emits MCU rows top to bottom (TJpgDec: MCUs of up to 16 rows) always fits.
 * Anything else makes bilinearBlock() return false; it never writes a wrong
 * value. No Arduino dependency: test_host/ checks it against a Python
 * reference of the TF formula.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* MCU rows of up to 16 pixels, plus the last row of the band above. */
constexpr int kBilinearRing = 17;

struct BilinearAxis {
    uint16_t lo, hi; /* the two source pixels */
    float frac;      /* weight of hi */
};

struct Bilinear {
    int in_w, in_h, out_w, out_h;
    float scale;     /* the input tensor's quantisation */
    int zero_point;
    int8_t *out;     /* out_h * out_w * 3, RGB */
    BilinearAxis *xs, *ys;
    uint8_t *rows;   /* kBilinearRing rows of out_w * 6 bytes: lo and hi RGB per output column */
    int16_t *owner;  /* source row held by each ring row, -1 for none */
    uint16_t *filled;
    int next_oy;     /* first output row not written yet */
};

/* Bytes of work memory bilinearBegin() needs for an output of out_w x out_h. */
size_t bilinearWorkBytes(int out_w, int out_h);

/* Start a frame of in_w x in_h. work must hold bilinearWorkBytes() bytes and
 * be 4-byte aligned. false if a size is out of range (1-4096, output 1-1024
 * per side) or scale is not positive. */
bool bilinearBegin(Bilinear &b, void *work, size_t work_bytes, int in_w, int in_h, int out_w, int out_h,
                   float scale, int zero_point, int8_t *out);

/* One decoded block: w x h RGB pixels at (x, y), row by row, 3 bytes each.
 * false if it lies outside the frame or would overwrite a row still needed. */
bool bilinearBlock(Bilinear &b, int x, int y, int w, int h, const uint8_t *rgb);

/* All output rows are written. */
bool bilinearDone(const Bilinear &b);
