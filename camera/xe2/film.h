#ifndef KZ_FILM_H
#define KZ_FILM_H
#include <stddef.h>
#include "../media/dng.h"
#include "../media/pairs.h"

// Scratch space belongs to the JPEG worker. The RAW mosaic and its preview stay intact.
enum { FILM_W = KZ_PREVIEW_W / 2, FILM_H = KZ_PREVIEW_H / 2, FILM_PAIRS = 4096, FILM_RUN = 64 };
struct film {
    uint32_t grain[2][FILM_PAIRS + FILM_RUN];
    uint8_t light[FILM_H][FILM_W], blur[FILM_H][FILM_W];
    uint16_t start[FILM_H], end[FILM_H];
    uint32_t seed;
    unsigned strength;
};

static inline uint32_t film_random(uint32_t state) { return state * 1664525u + 1013904223u; }

// Luma grain in small clusters. A shared component gives neighboring grains a little
// correlation. Increase its share with speed, without changing the pixel grid.
static void film_start(struct film *f, unsigned iso, uint32_t seed, unsigned strength, const uint8_t *preview)
{
    if (iso < 200) iso = 200;
    if (iso > 6400) iso = 6400;
    unsigned stop = 0;
    for (; iso >= 400; iso >>= 1) stop++;
    int gain = 17 + 6 * stop + (iso - 200) * 6 / 200;
    f->seed = seed * 2654435769u;
    f->strength = strength;
    uint32_t state = f->seed;
    for (unsigned i = 0; i < FILM_PAIRS / 2; i++) {
        state = film_random(state);
        unsigned offset = (state >> 10) & 4;
        int common = ((int)(state >> 24) - (int)(state >> 16 & 255)) * (int)(3 + stop);
        for (unsigned y = 0; y < 2; y++) {
            uint32_t sample = 0;
            for (unsigned x = 0; x < 2; x++) {
                state = film_random(state);
                int fine = (int)(state >> 24) - (int)(state >> 16 & 255);
                int value = ((common + 16 * fine) * gain + 4096) >> 13;
                sample |= (uint32_t)(uint8_t)value << (8 * x);
            }
            sample |= offset << 16;
            f->grain[y][i] = sample;
            // Balance both signs, with the counterpart far outside the run.
            f->grain[y][i + FILM_PAIRS / 2] = (offset << 16) |
                (uint8_t)-(int)(sample & 255) | (uint8_t)-(int)(sample >> 8 & 255) << 8;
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
                    // Bright warm sources reflect most. Suppress blue-only lights.
                    int v = (2 * rgb[0] + rgb[1] + rgb[2]) / 4 - 175;
                    if (v > 0) energy += v * v;
                }
            f->light[y][x] = (uint8_t)((energy * strength + 5120) / 10240);
        }
    // A narrow red rim and a weaker, twice as wide skirt. The second
    // convolution samples at a wider spacing, reusing the same scratch plane.
    for (int step = 1; step <= 2; step++) {
        for (int y = 0; y < FILM_H; y++)
            for (int x = 0; x < FILM_W; x++) {
                const uint8_t *p = f->light[y];
                f->blur[y][x] = (p[x < step ? 0 : x - step] + 2 * p[x] +
                                 p[x + step < FILM_W ? x + step : FILM_W - 1] + 2) >> 2;
            }
        for (int y = 0; y < FILM_H; y++)
            for (int x = 0; x < FILM_W; x++) {
                unsigned v = (f->blur[y < step ? 0 : y - step][x] + 2 * f->blur[y][x] +
                              f->blur[y + step < FILM_H ? y + step : FILM_H - 1][x] + 2) >> 2;
                if (step == 1) f->light[y][x] = (uint8_t)v;
                else f->light[y][x] = (2 * f->light[y][x] + 2 * v + 2) >> 2;
            }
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
    if (level >= 208) return 0;
    unsigned red = (energy * (208 - level) + 8192) >> 14;
    if (red > 116) red = 116;
    unsigned lift = (red * 5 + 4) >> 3;
    return red << 24 | (uint32_t)(uint8_t)-(int)(lift / 3) << 16 | lift * 257;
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

// All frame widths are multiples of 16 pixels, so each group has four complete stamps.
static void film_packed(const struct film *f, uint32_t *p, unsigned x, unsigned y, unsigned w)
{
    uint32_t state = film_row(f, y);
    if (f->strength) film_spill(f, x, y, w, p, NULL, NULL, NULL);
    for (unsigned i = 0; i < w / 4; i += FILM_RUN) {
        state = film_random(state);
        const uint32_t *grain = f->grain[y & 1] + (state >> 20);
        unsigned n = w / 4 - i < FILM_RUN ? w / 4 - i : FILM_RUN;
        uint32_t *out = p + i * 2;
        for (unsigned j = 0; j < n; j += 4, out += 8) {
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
            for (unsigned k = 0; k < 4; k++) {
                uint32_t stamp = grain[j + k];
                uint32_t *pair = (uint32_t *)((uint8_t *)(out + 2 * k) + (stamp >> 16));
                *pair = film_add(*pair, (uint16_t)stamp);
            }
        }
    }
}

// Software JPEG samples are centered, with two units per level.
static void film_planar(const struct film *f, int16_t *l, int16_t *b, int16_t *r, unsigned x, unsigned y, unsigned w)
{
    uint32_t state = film_row(f, y);
    const uint32_t *grain = NULL;
    if (f->strength) film_spill(f, x, y, w, NULL, l, b, r);
    for (unsigned i = 0; i < w; i += 4) {
        if (!(i % (4 * FILM_RUN))) {
            state = film_random(state);
            grain = f->grain[y & 1] + (state >> 20);
        }
        uint32_t stamp = *grain++;
        unsigned j = i + (stamp >> 17);
        l[j] = film_sample(l[j] + 2 * (int8_t)stamp);
        l[j + 1] = film_sample(l[j + 1] + 2 * (int8_t)(stamp >> 8));
    }
}
#endif
