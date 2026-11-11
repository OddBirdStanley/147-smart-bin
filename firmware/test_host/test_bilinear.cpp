/*
 * Host test for src/bilinear.cpp. Run: test_host/run.py
 *
 *   test_bilinear IN.rgb W H MCU_W MCU_H raster|shuffle OUT_W OUT_H SCALE ZP OUT.bin
 *   test_bilinear --selftest
 *
 * The first form feeds the W x H RGB image in IN.rgb to the resize in MCUs of
 * MCU_W x MCU_H, band by band and clipped at the right and bottom edges, as
 * the JPEG decoder emits them ("shuffle" mixes up the MCUs of each band), and
 * writes the int8 result to OUT.bin. SCALE is a C hex float, so both sides
 * use exactly the same float. run.py compares OUT.bin with its Python
 * reference of TensorFlow's bilinear formula. --selftest checks the refusals.
 */
#include "bilinear.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>
#include <vector>

namespace {

int g_fail;

void check(bool ok, const char *what)
{
    if (!ok) {
        g_fail++;
        fprintf(stderr, "test_bilinear: FAILED: %s\n", what);
    }
}

/* Work memory, 4-byte aligned as bilinearBegin() wants. */
struct Work {
    std::vector<uint32_t> words;
    size_t bytes;
    explicit Work(size_t n) : words((n + 3) / 4), bytes(n) {}
    void *data() { return words.data(); }
};

bool block(Bilinear &b, const std::vector<uint8_t> &img, int w, int x, int y, int bw, int bh)
{
    std::vector<uint8_t> px((size_t)bw * bh * 3);
    for (int r = 0; r < bh; r++) {
        memcpy(&px[(size_t)r * bw * 3], &img[((size_t)(y + r) * w + x) * 3], (size_t)bw * 3);
    }
    return bilinearBlock(b, x, y, bw, bh, px.data());
}

/* Rows 0..h-1 of a w-wide image, in MCUs of mw x mh. */
bool feed(Bilinear &b, const std::vector<uint8_t> &img, int w, int h, int mw, int mh, bool shuffle)
{
    unsigned seed = 147;
    for (int y = 0; y < h; y += mh) {
        std::vector<int> xs;
        for (int x = 0; x < w; x += mw) {
            xs.push_back(x);
        }
        for (size_t i = xs.size(); shuffle && i > 1; i--) {
            seed = seed * 1103515245u + 12345u;
            std::swap(xs[i - 1], xs[(seed >> 16) % i]);
        }
        for (int x : xs) {
            if (!block(b, img, w, x, y, x + mw <= w ? mw : w - x, y + mh <= h ? mh : h - y)) {
                return false;
            }
        }
    }
    return true;
}

int selftest()
{
    const int W = 100, H = 75, OW = 96, OH = 96;
    std::vector<uint8_t> img((size_t)W * H * 3, 7);
    std::vector<int8_t> out((size_t)OW * OH * 3);
    Work work(bilinearWorkBytes(OW, OH));
    Bilinear b;

    check(!bilinearBegin(b, work.data(), work.bytes - 1, W, H, OW, OH, 1.0f, -128, out.data()),
          "begin accepted a short work buffer");
    check(!bilinearBegin(b, work.data(), work.bytes, W, H, OW, OH, 0.0f, -128, out.data()), "begin accepted scale 0");
    check(!bilinearBegin(b, work.data(), work.bytes, 0, H, OW, OH, 1.0f, -128, out.data()), "begin accepted width 0");
    check(!bilinearBegin(b, work.data(), work.bytes, W, 4097, OW, OH, 1.0f, -128, out.data()),
          "begin accepted height 4097");

    check(bilinearBegin(b, work.data(), work.bytes, W, H, OW, OH, 1.0f, -128, out.data()), "begin");
    const std::vector<uint8_t> mcu(16 * 16 * 3, 7);
    check(!bilinearBlock(b, 96, 0, 8, 8, mcu.data()), "accepted a block past the right edge");
    check(!bilinearBlock(b, 0, 72, 8, 8, mcu.data()), "accepted a block past the bottom edge");
    check(!bilinearBlock(b, -1, 0, 1, 1, mcu.data()), "accepted x = -1");
    check(!bilinearBlock(b, 0, 0, 1, 1, nullptr), "accepted no pixels");

    /* Every source row is needed here, so 32 rows at once overrun the ring. */
    check(bilinearBegin(b, work.data(), work.bytes, W, H, OW, OH, 1.0f, -128, out.data()), "begin");
    check(!block(b, img, W, 0, 0, W, 32), "accepted 32 rows in one block");

    /* Not done until the last rows are in; then every value is written. */
    memset(out.data(), 0x55, out.size());
    check(bilinearBegin(b, work.data(), work.bytes, W, H, OW, OH, 1.0f, -128, out.data()), "begin");
    check(feed(b, img, W, 72, 16, 8, false), "feeding rows 0-71");
    check(!bilinearDone(b), "done before the last rows");
    check(block(b, img, W, 0, 72, W, 3), "feeding rows 72-74");
    check(bilinearDone(b), "not done after the last rows");
    bool all = true;
    for (int8_t v : out) {
        all = all && v == 7 - 128;
    }
    check(all, "a flat image of 7 did not give -121 everywhere");

    printf("bilinear self-test: %d failed\n", g_fail);
    return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0) {
        return selftest();
    }
    if (argc != 12) {
        fprintf(stderr, "usage: %s IN.rgb W H MCU_W MCU_H raster|shuffle OUT_W OUT_H SCALE ZP OUT.bin\n"
                        "       %s --selftest\n", argv[0], argv[0]);
        return EXIT_FAILURE;
    }
    const int w = atoi(argv[2]), h = atoi(argv[3]), mw = atoi(argv[4]), mh = atoi(argv[5]);
    const bool shuffle = strcmp(argv[6], "shuffle") == 0;
    const int ow = atoi(argv[7]), oh = atoi(argv[8]);
    const float scale = strtof(argv[9], nullptr);
    const int zp = atoi(argv[10]);

    std::vector<uint8_t> img((size_t)w * h * 3);
    FILE *f = fopen(argv[1], "rb");
    if (f == nullptr || fread(img.data(), 1, img.size(), f) != img.size()) {
        fprintf(stderr, "test_bilinear: cannot read %s\n", argv[1]);
        return EXIT_FAILURE;
    }
    fclose(f);

    std::vector<int8_t> out((size_t)ow * oh * 3, 0x55);
    Work work(bilinearWorkBytes(ow, oh));
    Bilinear b;
    if (!bilinearBegin(b, work.data(), work.bytes, w, h, ow, oh, scale, zp, out.data()) ||
        !feed(b, img, w, h, mw, mh, shuffle) || !bilinearDone(b)) {
        fprintf(stderr, "test_bilinear: the resize refused or did not finish %dx%d in %dx%d MCUs\n", w, h, mw, mh);
        return EXIT_FAILURE;
    }
    f = fopen(argv[11], "wb");
    if (f == nullptr || fwrite(out.data(), 1, out.size(), f) != out.size() || fclose(f) != 0) {
        fprintf(stderr, "test_bilinear: cannot write %s\n", argv[11]);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
