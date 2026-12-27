#ifndef KZ_FILM_H
#define KZ_FILM_H
#include <stddef.h>
#include "../media/dng.h"
#include "../media/pairs.h"

// Scratch space belongs to the JPEG worker. The RAW mosaic and its preview stay intact.
enum { FILM_W = KZ_PREVIEW_W / 2, FILM_H = KZ_PREVIEW_H / 2, FILM_PAIRS = 4096, FILM_STEP = 16, FILM_RUN = 16 };
struct film {
    uint32_t grain[2][FILM_PAIRS + FILM_RUN];
    uint8_t light[FILM_H][FILM_W], blur[FILM_H][FILM_W];
    uint16_t start[FILM_H], end[FILM_H];
    uint32_t seed;
    unsigned strength;
};

static inline uint32_t film_random(uint32_t state) { return state * 1664525u + 1013904223u; }

// Make a bank of tiny clusters. A shared component joins four neighboring grains,
// independent components keep the individual grains irregular. The difference of
// two uniform draws gives each component a symmetric triangular distribution.
static void film_start(struct film *f, unsigned iso, uint32_t seed, unsigned strength, const uint8_t *preview)
{
    unsigned gain = 9;
    if (iso < 200) iso = 200;
    if (iso > 6400) iso = 6400;
    for (; iso >= 400; iso >>= 1) gain += 5;
    gain += (iso - 200) * 5 / 200;
    f->seed = seed * 2654435769u;
    f->strength = strength;
    uint32_t state = f->seed;
    // Jitter one of eight pairs. A new start every 16 clusters avoids
    // the seams of a tiled texture. The low half holds the byte offset.
    for (unsigned i = 0; i < FILM_PAIRS; i++) {
        state = film_random(state);
        unsigned offset = (state >> 29) * 4;
        state = film_random(state);
        int common = (int)(state >> 24) - (int)(state >> 16 & 255);
        for (unsigned y = 0; y < 2; y++) {
            uint32_t sample = offset;
            for (unsigned x = 0; x < 2; x++) {
                state = film_random(state);
                int noise = common + 2 * ((int)(state >> 24) - (int)(state >> 16 & 255));
                int value = (noise * (int)gain + 256) >> 9;
                sample |= (uint32_t)(uint8_t)value << (16 + 8 * x);
            }
            f->grain[y][i] = sample;
            if (i < FILM_RUN) f->grain[y][i + FILM_PAIRS] = sample;
        }
    }
    if (!strength) return;
    // Isolate highlights before smoothing. Each cell covers 12 x 12 sensor pixels.
    for (int y = 0; y < FILM_H; y++)
        for (int x = 0; x < FILM_W; x++) {
            const uint8_t *p = preview + 6 * (y * KZ_PREVIEW_W + x);
            unsigned energy = 0;
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 6; i += 3) {
                    const uint8_t *rgb = p + j * 3 * KZ_PREVIEW_W + i;
                    int v = (rgb[0] + 2 * rgb[1] + rgb[2]) / 4 - 191;
                    if (v > 0) energy += v * v;
                }
            f->light[y][x] = (uint8_t)((energy * strength + 4096) >> 13);
        }
    // Two separable binomial passes, with replicated boundaries.
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < FILM_H; y++)
            for (int x = 0; x < FILM_W; x++) {
                const uint8_t *p = f->light[y] + x;
                f->blur[y][x] = (p[x ? -1 : 0] + 2 * *p + p[x + 1 < FILM_W] + 2) >> 2;
            }
        for (int y = 0; y < FILM_H; y++)
            for (int x = 0; x < FILM_W; x++)
                f->light[y][x] = (f->blur[y ? y - 1 : y][x] + 2 * f->blur[y][x] +
                                  f->blur[y + 1 < FILM_H ? y + 1 : y][x] + 2) >> 2;
    }
    // Ignore empty margins once per grid row, including interpolation support.
    for (unsigned y = 0; y < FILM_H; y++) {
        unsigned a = 0, b = FILM_W;
        while (a < b && !f->light[y][a]) a++;
        while (b > a && !f->light[y][b - 1]) b--;
        f->start[y] = a == b ? KZ_PHOTO_W : a ? 12 * a - 6 : 0;
        f->end[y] = a == b ? 0 : b * 12 + 6;
    }
}

static inline uint32_t film_add(uint32_t pair, uint32_t delta)
{
#ifdef __ARM_FEATURE_DSP
    return (uint32_t)__qadd8((int32_t)(pair ^ 0x80808080u), (int32_t)delta) ^ 0x80808080u;
#else
    uint32_t result = 0;
    for (unsigned i = 0; i < 32; i += 8) {
        int v = (uint8_t)(pair >> i) + (int8_t)(delta >> i);
        result |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << i;
    }
    return result;
#endif
}

// Bilinear interpolation between cell centers. A bright source cannot reflect
// back into itself. Warm spill raises red most and green a little (Y Y Cb Cr).
static inline uint32_t film_glow(unsigned energy, unsigned level)
{
    if (level >= 224) return 0;
    unsigned red = (energy * (224 - level) + 73728) / 147456;
    return red * 0x01000101u | (uint32_t)(uint8_t)-(int)(red / 2) << 16;
}

// Interpolate one scanline at a time. Skip entire runs outside the halo.
static inline int16_t film_sample(int v) { return v < -256 ? -256 : v > 255 ? 255 : (int16_t)v; }
static inline __attribute__((always_inline)) void film_spill(const struct film *f, unsigned x, unsigned y, unsigned w,
                                                           uint32_t *packed, int16_t *l, int16_t *b, int16_t *r)
{
    unsigned row = (y + 6) / 12, v = (y + 6) % 12;
    unsigned a = row ? row - 1 : 0, btm = row < FILM_H ? row : FILM_H - 1;
    const uint8_t *top = f->light[a], *bottom = f->light[btm];
    unsigned begin = f->start[a] < f->start[btm] ? f->start[a] : f->start[btm];
    unsigned limit = f->end[a] > f->end[btm] ? f->end[a] : f->end[btm];
    if (limit <= x || begin >= x + w) return;
    if (limit < x + w) w = limit - x;
    unsigned first = begin > x ? begin - x : 0;
    x += first;
    unsigned col = (x + 6) / 12, phase = (x + 6) % 12, prev = col ? col - 1 : 0;
    int left = top[prev] * (12 - v) + bottom[prev] * v;
    for (unsigned i = first; i < w; col++, phase = 0) {
        unsigned next = col < FILM_W ? col : FILM_W - 1;
        int right = top[next] * (12 - v) + bottom[next] * v;
        unsigned end = i + 12 - phase;
        if (end > w) end = w;
        if (left | right) {
            int step = right - left, energy = 12 * left + (int)phase * step;
            for (; i < end; i += 2, energy += 2 * step) {
                unsigned level = packed ? packed[i / 2] & 255 : (unsigned)(l[i] + 256) >> 1;
                uint32_t halo = film_glow(energy, level);
                if (packed) packed[i / 2] = film_add(packed[i / 2], halo);
                else {
                    l[i] = film_sample(l[i] + 2 * (int8_t)halo);
                    l[i + 1] = film_sample(l[i + 1] + 2 * (int8_t)halo);
                    b[i / 2] = film_sample(b[i / 2] + 2 * (int8_t)(halo >> 16));
                    r[i / 2] = film_sample(r[i / 2] + 2 * (int8_t)(halo >> 24));
                }
            }
        }
        i = end;
        left = right;
    }
}

static uint32_t film_row(const struct film *f, unsigned y)
{
    uint32_t random = film_random(f->seed + (y >> 1) * 2246822519u);
    random = (random ^ (random >> 16)) * 0x85ebca6bu;
    return random;
}

static void film_packed(const struct film *f, uint32_t *p, unsigned x, unsigned y, unsigned w)
{
    uint32_t state = film_row(f, y);
    const uint32_t *grain = NULL;
    if (f->strength) film_spill(f, x, y, w, p, NULL, NULL, NULL);
    for (unsigned i = 0; i + FILM_STEP <= w; i += FILM_STEP) {
        if (!(i % (FILM_STEP * FILM_RUN))) {
            state = film_random(state);
            grain = f->grain[y & 1] + (state >> 20);
        }
        uint32_t stamp = *grain++;
        uint32_t *at = p + i / 2 + (uint16_t)stamp / 4;
        *at = film_add(*at, stamp >> 16);
    }
}

// Software JPEG samples are centered, with two units per level.
static void film_planar(const struct film *f, int16_t *l, int16_t *b, int16_t *r, unsigned x, unsigned y, unsigned w)
{
    uint32_t state = film_row(f, y);
    const uint32_t *grain = NULL;
    if (f->strength) film_spill(f, x, y, w, NULL, l, b, r);
    for (unsigned i = 0; i + FILM_STEP <= w; i += FILM_STEP) {
        if (!(i % (FILM_STEP * FILM_RUN))) {
            state = film_random(state);
            grain = f->grain[y & 1] + (state >> 20);
        }
        uint32_t stamp = *grain++;
        unsigned j = i + (uint16_t)stamp / 2;
        l[j] = film_sample(l[j] + 2 * (int8_t)(stamp >> 16));
        l[j + 1] = film_sample(l[j + 1] + 2 * (int8_t)(stamp >> 24));
    }
}
#endif
