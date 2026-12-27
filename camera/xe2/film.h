#ifndef KZ_FILM_H
#define KZ_FILM_H
#include <stddef.h>
#include "../media/dng.h"
#include "../media/pairs.h"

// Scratch space belongs to the JPEG worker. The RAW mosaic and its preview stay intact.
enum { FILM_RIM = 8, FILM_GLOW = 64, FILM_AHEAD = FILM_GLOW - 2, FILM_ROWS = 2 * FILM_GLOW + 1, FILM_PAIRS = 4096, FILM_RUN = 64 };
struct film {
    uint32_t grain[2][FILM_PAIRS + FILM_RUN];
    uint8_t source[FILM_ROWS][KZ_PHOTO_W];
    struct film_tent {
        int32_t slope[KZ_PHOTO_W], sum[KZ_PHOTO_W + 2 * FILM_GLOW + 2];
    } rim, glow;
    struct film_range { uint16_t first, end; } span[FILM_ROWS], active;
    int32_t third[KZ_PHOTO_W], second[KZ_PHOTO_W];
    uint16_t scatter[4096];
    uint32_t seed;
    unsigned strength;
};

static inline uint32_t film_random(uint32_t state) { return state * 1664525u + 1013904223u; }

// A failed hardware encode can restart the same exposure in software.
static void film_reset(struct film *f)
{
    for (unsigned i = 0; i < FILM_ROWS; i++) f->span[i] = (struct film_range){KZ_PHOTO_W, 0};
    for (unsigned i = 0; i < KZ_PHOTO_W; i++) f->third[i] = f->second[i] = 0;
    f->rim = (struct film_tent){0};
    f->glow = (struct film_tent){0};
}

// Luma grain in small clusters. A shared component gives neighboring grains a little
// correlation. Increase its share with speed, without changing the pixel grid.
static void film_start(struct film *f, unsigned iso, uint32_t seed, unsigned strength)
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
    if (strength) {
        // A soft shoulder keeps broad highlights from flooding the shadows.
        // Retain four fractional bits of intensity for small distant lights.
        for (unsigned i = 0; i < 4096; i++) {
            unsigned v = i < 192 ? 4 * i : i < 640 ? 576 + i : 1216 + (i - 640) / 12;
            f->scatter[i] = (v * strength + 8) >> 4;
        }
        film_reset(f);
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

// Reject alternating color from the X-Trans reconstruction. Average chroma
// along each axis with weights 1:2:2:2:1, keeping both lumas intact.
static inline uint32_t film_average(uint32_t a, uint32_t b)
{
#ifdef __ARM_FEATURE_DSP
    return __uhadd8(a, b);
#else
    return (a & b) + (((a ^ b) & 0xfefefefeu) >> 1);
#endif
}

static inline unsigned film_distance(uint32_t a, uint32_t b)
{
#ifdef __ARM_FEATURE_DSP
    return __usad8(a, b);
#else
    unsigned d = 0;
    for (int i = 0; i < 32; i += 8) {
        int v = (uint8_t)(a >> i) - (uint8_t)(b >> i);
        d += v < 0 ? -v : v;
    }
    return d;
#endif
}

// Probe opposite corners of each JPEG unit. Skip flat areas, including sky.
// Work down each column so the original line above stays in a register.
static void film_chroma(uint32_t *p, unsigned pitch, unsigned w, unsigned h)
{
    for (unsigned y = 0; y < h; y += 8, p += 8 * pitch) {
        for (unsigned x = 0; x < w / 2; x += 8) {
            uint32_t *q = p + x;
            if (film_distance(q[0], q[7 * pitch + 7]) + film_distance(q[7], q[7 * pitch]) < 224) continue;
            for (unsigned j = 0; j < 8; j++) {
                uint32_t *row = q + j * pitch;
                uint32_t left = x ? row[-1] : row[0];
                uint32_t outer = x ? row[-2] : left;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
                for (unsigned k = 0; k < 8; k++) {
                    uint32_t here = row[k], right = x + k + 1 < w / 2 ? row[k + 1] : here;
                    uint32_t far = x + k + 2 < w / 2 ? row[k + 2] : right;
                    uint32_t smooth = film_average(film_average(left, right), film_average(here, film_average(outer, far)));
                    outer = left;
                    row[k] = (here & 65535) | (smooth & 0xffff0000u);
                    left = here;
                }
            }
            for (unsigned k = 0; k < 8; k++) {
                uint32_t *v = q + k;
                uint32_t here = *v, above = y ? *(v - pitch) : here;
                uint32_t outer = y ? *(v - 2 * pitch) : above;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
                for (unsigned j = 0; j < 8; j++) {
                    v = q + k + j * pitch;
                    uint32_t below = y + j + 1 < h ? v[pitch] : here;
                    uint32_t far = y + j + 2 < h ? v[2 * pitch] : below;
                    uint32_t smooth = film_average(film_average(above, below), film_average(here, film_average(outer, far)));
                    outer = above;
                    *v = (here & 65535) | (smooth & 0xffff0000u);
                    above = here;
                    here = below;
                }
            }
        }
    }
}

// Extract before blurring. Even a single hot pixel contributes, and a saturated
// red lamp can emit through the red-sensitive layer at relatively low luma.
static inline unsigned film_light(unsigned y, int cr)
{
    int v = (int)y + (cr > 0 ? cr : 0) - 168;
    return v <= 0 ? 0 : v >= 80 ? 250 : (unsigned)(v * v * 5 + 64) >> 7;
}

static void film_source(struct film *f, unsigned y, unsigned w, const uint32_t *packed,
                        const int16_t *l, const int16_t *r)
{
    struct film_range span = {KZ_PHOTO_W, 0};
    uint8_t *out = f->source[y % FILM_ROWS];
    for (unsigned i = 0; i < w; i += 2) {
        uint32_t pair = packed ? packed[i / 2] : 0;
        // Both lumas below 128 and Cr below 168 cannot cross the threshold.
        if (packed && !(pair & 0x8080) && pair < 0xa8000000u) {
            out[i] = out[i + 1] = 0;
            continue;
        }
        int cr = packed ? (int)(pair >> 24) - 128 : r[i / 2] >> 1;
        out[i] = film_light(packed ? pair & 255 : (unsigned)(l[i] + 256) >> 1, cr);
        out[i + 1] = film_light(packed ? pair >> 8 & 255 : (unsigned)(l[i + 1] + 256) >> 1, cr);
        if (out[i] | out[i + 1]) {
            if (!span.end) span.first = i;
            span.end = i + 2;
        }
    }
    f->span[y % FILM_ROWS] = span;
}

// The second difference of a triangular kernel is three taps. Accumulate
// twice along each axis at native pixel spacing. No preview or resampling.
static void film_vertical(struct film *f, struct film_tent *t, int y, int h, int radius)
{
    y--;  // Integrating the second difference twice advances the result one sample.
    const uint8_t *a = y + radius < h ? f->source[(y + radius) % FILM_ROWS] : NULL;
    const uint8_t *b = y >= 0 ? f->source[y % FILM_ROWS] : NULL;
    const uint8_t *c = y >= radius ? f->source[(y - radius) % FILM_ROWS] : NULL;
    for (unsigned i = f->active.first; i < f->active.end; i++) {
        t->slope[i] += (a ? a[i] : 0) - 2 * (b ? b[i] : 0) + (c ? c[i] : 0);
        t->sum[FILM_GLOW + 1 + i] += t->slope[i];
    }
}

// Four 32-pixel boxes produce a rounded outer glow. Their fourth difference
// has just five taps, so the cost does not grow with the area of a light.
// Center four integrations at -2, with taps 32 pixels apart. Each axis
// has gain 32^4. Shift the vertical sum by 16 before the horizontal pass
// to keep four fractional bits without overflowing a 32-bit accumulator.
static const uint8_t *film_at(const struct film *f, int y, int h)
{
    return y < 0 || y >= h ? NULL : f->source[y % FILM_ROWS];
}

static void film_outer(struct film *f, int y, int h)
{
    const uint8_t *a = film_at(f, y + 62, h), *b = film_at(f, y + 30, h);
    const uint8_t *c = film_at(f, y - 2, h), *d = film_at(f, y - 34, h), *e = film_at(f, y - 66, h);
    for (unsigned i = f->active.first; i < f->active.end; i++) {
        f->third[i] += (a ? a[i] : 0) + (e ? e[i] : 0) + 6 * (c ? c[i] : 0)
                       - 4 * ((b ? b[i] : 0) + (d ? d[i] : 0));
        f->second[i] += f->third[i];
        f->glow.slope[i] += f->second[i];
        f->glow.sum[FILM_GLOW + 2 + i] += f->glow.slope[i];
    }
}

static void film_line(struct film *f, int y, int h)
{
    // The ring includes the departing row of the widest kernel. A column
    // can be skipped only once its running sum and slope have both returned to zero.
    struct film_range range = {KZ_PHOTO_W, 0};
    for (unsigned i = 0; i < FILM_ROWS; i++) {
        if (f->span[i].first < range.first) range.first = f->span[i].first;
        if (f->span[i].end > range.end) range.end = f->span[i].end;
    }
    f->active = range;
    if (!range.end) return;
    if (!y) {
        for (int i = 1 - FILM_GLOW; i < 0; i++) {
            film_outer(f, i, h);
            if (i > -FILM_RIM) film_vertical(f, &f->rim, i, h, FILM_RIM);
        }
    }
    film_outer(f, y, h);
    film_vertical(f, &f->rim, y, h, FILM_RIM);
}

struct film_scan { int slope; uint32_t sum; };
static inline unsigned film_step(struct film_scan *v, const int32_t *p, int radius)
{
    v->slope += p[-radius - 1] - 2 * p[-1] + p[radius - 1];
    v->sum += (uint32_t)v->slope;
    return v->sum;
}

// Preserve white cores. The inner reflection is red, the broad haze lifts
// the other channels too. 4:2:2 shares only the chroma of the two pixels.
static inline uint32_t film_glow(unsigned near, unsigned far, unsigned level)
{
    if (level >= 208) return 0;
    unsigned dark = 208 - level;
    unsigned red = ((2 * near + far) * dark * dark + (1u << 21)) >> 22;
    if (red > 112) red = 112;
    unsigned lift = ((red * 5 + 4) >> 3) + ((far * dark + 32768) >> 16);
    return red << 24 | lift;
}

static inline int16_t film_sample(int v) { return v < -256 ? -256 : v > 255 ? 255 : (int16_t)v; }
static inline __attribute__((always_inline)) void film_spill(const struct film *f, unsigned w,
                                                           uint32_t *packed, int16_t *l, int16_t *b, int16_t *r)
{
    if (!f->active.end) return;
    unsigned start = f->active.first > FILM_GLOW ? f->active.first - FILM_GLOW : 0;
    if (w > f->active.end + FILM_GLOW) w = f->active.end + FILM_GLOW;
    struct film_scan rim = {0}, glow = {0};
    int third = 0, second = 0;
    const int32_t *a = f->rim.sum + FILM_GLOW + 1, *z = f->glow.sum + FILM_GLOW + 2;
    for (int i = 1 - FILM_GLOW; i < 0; i++) {
        // The left padding is zero.
        if (i >= -FILM_AHEAD) {
            const int32_t *p = z + start + i;
            third += (p[62] >> 16) - 4 * (p[30] >> 16);
            second += third;
            glow.sum += (uint32_t)(glow.slope += second);
        }
        if (i > -FILM_RIM) rim.sum += (uint32_t)(rim.slope += a[(int)start + i + FILM_RIM - 1]);
    }
    for (unsigned i = start; i < w; i += 2) {
        uint32_t halo[2];
        for (unsigned j = 0; j < 2; j++) {
            unsigned n = film_step(&rim, a + i + j, FILM_RIM) >> 12;
            const int32_t *p = z + i + j;
            third += (p[62] >> 16) + (p[-66] >> 16) + 6 * (p[-2] >> 16)
                     - 4 * ((p[30] >> 16) + (p[-34] >> 16));
            second += third;
            glow.sum += (uint32_t)(glow.slope += second);
            unsigned g = glow.sum >> 20;
            unsigned level = packed ? packed[i / 2] >> (8 * j) & 255 : (unsigned)(l[i + j] + 256) >> 1;
            halo[j] = film_glow(n * f->strength, f->scatter[g], level);
        }
        unsigned red = ((halo[0] >> 24) + (halo[1] >> 24) + 1) / 2;
        unsigned lift = (red * 5 + 4) >> 3;
        if (packed) {
            uint32_t delta = red << 24 | (uint32_t)(uint8_t)-(int)(lift / 3) << 16 |
                             (halo[0] & 255) | (halo[1] & 255) << 8;
            packed[i / 2] = film_add(packed[i / 2], delta);
        } else {
            l[i] = film_sample(l[i] + 2 * (int8_t)halo[0]);
            l[i + 1] = film_sample(l[i + 1] + 2 * (int8_t)halo[1]);
            b[i / 2] = film_sample(b[i / 2] - 2 * (int)(lift / 3));
            r[i / 2] = film_sample(r[i / 2] + 2 * (int)red);
        }
    }
}

static uint32_t film_row(const struct film *f, unsigned y)
{
    uint32_t random = film_random(f->seed + (y >> 1) * 2246822519u);
    random = (random ^ (random >> 16)) * 0x85ebca6bu;
    return random;
}

// All frame widths are multiples of 16 pixels, so each group has four complete stamps.
static void film_packed(const struct film *f, uint32_t *p, unsigned y, unsigned w)
{
    uint32_t state = film_row(f, y);
    if (f->strength) film_spill(f, w, p, NULL, NULL, NULL);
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
static void film_planar(const struct film *f, int16_t *l, int16_t *b, int16_t *r, unsigned y, unsigned w)
{
    uint32_t state = film_row(f, y);
    const uint32_t *grain = NULL;
    if (f->strength) film_spill(f, w, NULL, l, b, r);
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
