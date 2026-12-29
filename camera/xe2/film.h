#ifndef KZ_FILM_H
#define KZ_FILM_H
#include <stddef.h>
#include "../media/dng.h"
#include "../media/pairs.h"

// Scratch space belongs to the JPEG worker. The RAW mosaic and its preview stay intact.
enum { FILM_BLOCK = 32, FILM_COLS = KZ_PHOTO_W / FILM_BLOCK,
       FILM_RIM = 8, FILM_GLOW = 64, FILM_AHEAD = FILM_GLOW - 2, FILM_ROWS = 2 * FILM_GLOW + 1,
       FILM_PAIRS = 4096, FILM_RUN = 64 };
struct film {
    uint32_t grain[2][FILM_PAIRS + FILM_RUN];
    _Alignas(4) uint8_t source[FILM_ROWS][KZ_PHOTO_W];
    struct film_tent {
        int32_t slope[KZ_PHOTO_W], sum[KZ_PHOTO_W + 2 * FILM_GLOW + 2];
    } rim, glow;
    struct film_range { uint16_t first, end; } active, run[(FILM_COLS + 1) / 2];
    uint16_t until[FILM_COLS], runs;  // first row after the last vertical tap
    uint8_t shield[(KZ_PHOTO_H + 63) / 64][(KZ_PHOTO_W + 63) / 64];
    uint8_t zero[KZ_PHOTO_W], light[384];
    int32_t third[KZ_PHOTO_W], second[KZ_PHOTO_W];
    uint16_t scatter[4096];
    uint32_t seed;
    unsigned strength;
};

static inline uint32_t film_random(uint32_t state) { return state * 1664525u + 1013904223u; }

// A failed hardware encode can restart the same exposure in software.
static void film_reset(struct film *f)
{
    for (unsigned i = 0; i < sizeof f->shield; i++) ((uint8_t *)f->shield)[i] = 0;
    for (unsigned i = 0; i < FILM_COLS; i++) f->until[i] = 0;
    for (unsigned i = 0; i < KZ_PHOTO_W; i++) f->zero[i] = 0;
    f->runs = 0;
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
        for (int i = 0; i < 384; i++) {
            int v = i - 168;
            f->light[i] = v <= 0 ? 0 : v >= 80 ? 250 : (v * v * 5 + 64) >> 7;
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

// Work on packed bytes. Only the upper two (Cb and Cr) are written back.
static inline uint32_t film_average(uint32_t a, uint32_t b)
{
#ifdef __ARM_FEATURE_DSP
    return __uhadd8(a, b);
#else
    return (a & b) + (((a ^ b) & 0xfefefefeu) >> 1);
#endif
}

static inline unsigned film_luma_distance(uint32_t a, uint32_t b)
{
    a &= 65535;
    b &= 65535;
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

// Bound a color spike by the colors on either side of the edge. Saturated
// byte subtraction keeps the channels independent, including at 0 and 255.
static inline uint32_t film_excess(uint32_t a, uint32_t b)
{
#ifdef __ARM_FEATURE_DSP
    return __uqsub8(a, b);
#else
    uint32_t out = 0;
    for (unsigned i = 0; i < 32; i += 8) {
        unsigned x = (uint8_t)(a >> i), y = (uint8_t)(b >> i);
        if (x > y) out |= (x - y) << i;
    }
    return out;
#endif
}

static inline uint32_t film_bound(uint32_t here, uint32_t a, uint32_t b)
{
    uint32_t delta = film_excess(a, b), lo = a - delta, hi = b + delta;
    return here + film_excess(lo, here) - film_excess(here, hi);
}

// X-Trans false color can occupy two or three rows beside a hard edge.
// Sample across it in both directions, using the original lumas throughout.
// All still frames consist of whole 16 x 8 JPEG units.
static void film_chroma_vertical(uint32_t *q, unsigned pitch, unsigned y, unsigned h)
{
    for (unsigned k = 0; k < 8; k++) {
        uint32_t *v = q + k;
        uint32_t a = y ? *(v - pitch) : *v, b = y ? *(v - 2 * pitch) : a;
        uint32_t c = y ? *(v - 3 * pitch) : a, d = y ? *(v - 4 * pitch) : a;
        uint32_t e = y ? *(v - 5 * pitch) : a;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (unsigned j = 0; j < 8; j++) {
            v = q + k + j * pitch;
            uint32_t here = *v, below = y + j + 1 < h ? v[pitch] : here;
            uint32_t near = y + j + 4 < h ? v[4 * pitch] : below;
            uint32_t far = y + j + 5 < h ? v[5 * pitch] : near;
            uint32_t smooth = film_average(here, film_average(a, below));
            uint32_t color = film_bound(smooth, film_average(d, e), film_average(near, far));
            *v = (here & 65535) | (color & 0xffff0000u);
            e = d;
            d = c;
            c = b;
            b = a;
            a = here;
        }
    }
}

// Save the selected columns for one strip. Delay its vertical pass until
// the next strip has clean horizontal neighbors, without probing it twice.
// `quick` corrects only the hardest edges, for a burst that is filling the RAM.
static __attribute__((noinline)) void film_chroma(uint32_t *p, unsigned pitch, unsigned w, unsigned h, bool quick)
{
    uint16_t columns[2][KZ_PHOTO_W / 16];
    unsigned previous = 0, across = quick ? 176 : 112, inside = quick ? 90 : 52;
    for (unsigned y = 0; y < h; y += 8, p += 8 * pitch) {
        unsigned current = 0, strip = y / 8 % 2;
        const uint32_t *top = y ? p - 2 * pitch : p;
        const uint32_t *bottom = p + (y + 8 < h ? 9 : 7) * pitch;
        for (unsigned x = 0; x < w / 2; x += 8) {
            uint32_t *q = p + x;
            // Cross the unit boundaries, including a step exactly at a seam.
            unsigned l = x ? x - 1 : 0, r = x + 8 < w / 2 ? x + 8 : x + 7;
            unsigned contrast = film_luma_distance(top[l], bottom[r]) + film_luma_distance(top[r], bottom[l]);
            if (contrast < across && film_luma_distance(q[3 * pitch + 3], top[l]) < inside &&
                (quick || film_luma_distance(q[4 * pitch + 5], bottom[r]) < inside)) continue;
            columns[strip][current++] = (uint16_t)x;
            for (unsigned j = 0; j < 8; j++) {
                uint32_t *row = q + j * pitch;
                uint32_t left = x ? row[-1] : row[0], outer = x ? row[-2] : left;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
                for (unsigned k = 0; k < 8; k++) {
                    uint32_t here = row[k], right = x + k + 1 < w / 2 ? row[k + 1] : here;
                    uint32_t far = x + k + 2 < w / 2 ? row[k + 2] : right;
                    uint32_t smooth = film_average(here, film_average(left, right));
                    uint32_t c = film_bound(smooth, outer, far);
                    row[k] = (here & 65535) | (c & 0xffff0000u);
                    outer = left;
                    left = here;
                }
            }
        }
        for (unsigned i = 0; i < previous; i++)
            film_chroma_vertical(p - 8 * pitch + columns[strip ^ 1][i], pitch, y - 8, h);
        previous = current;
    }
    for (unsigned i = 0; i < previous; i++)
        film_chroma_vertical(p - 8 * pitch + columns[(h / 8 - 1) % 2][i], pitch, h - 8, h);
}

// Both lumas must be at least 208 to reject all reflected light.
static inline uint32_t film_receiver(uint32_t pair)
{
#ifdef __ARM_FEATURE_DSP
    return __uqsub8(0xd0d0, pair);
#else
    return (pair & 255) < 208 || ((pair >> 8) & 255) < 208;
#endif
}

// A whole bright tile can still light up its neighbors. Omit emitters only
// when every pixel within the 62-pixel reach of the filter is protected.
static void film_protect(struct film *f, const uint32_t *p, unsigned pitch, unsigned w, unsigned h)
{
    unsigned rows = (h + 63) / 64, cols = (w + 63) / 64;
    for (unsigned y = 0; y < rows; y++)
        for (unsigned x = 0; x < cols; x++) {
            unsigned end = (x + 1) * 32 < w / 2 ? (x + 1) * 32 : w / 2;
            unsigned dark = 0;
            for (unsigned j = y * 64; j < h && j < (y + 1) * 64 && !dark; j++) {
                const uint32_t *q = p + j * pitch;
                for (unsigned i = x * 32; i < end; i += 4) {
                    dark |= film_receiver(q[i]) | film_receiver(q[i + 1]) |
                            film_receiver(q[i + 2]) | film_receiver(q[i + 3]);
                    if (dark) break;
                }
            }
            f->shield[y][x] = !dark;
        }
    for (unsigned y = 0; y < rows; y++)
        for (unsigned x = 0; x < cols; x++) {
            unsigned all = 1;
            for (unsigned j = y ? y - 1 : 0; j < rows && j <= y + 1; j++)
                for (unsigned i = x ? x - 1 : 0; i < cols && i <= x + 1; i++)
                    all &= f->shield[j][i];
            f->shield[y][x] |= all << 1;
        }
}

// If both Y values are at most 128 and Cr at most 168, even their
// maximum combined warmth is below the light table's first nonzero entry.
static inline uint32_t film_candidate(uint32_t pair)
{
#ifdef __ARM_FEATURE_DSP
    return __uqsub8(pair, 0xa8ff8080u);
#else
    return (pair & 255) > 128 || ((pair >> 8) & 255) > 128 || (pair >> 24) > 168;
#endif
}

static inline bool film_dark(const uint32_t *p)
{
    uint32_t any = 0;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
    for (unsigned i = 0; i < FILM_BLOCK / 2; i++) any |= film_candidate(p[i]);
    return !any;
}

// Keep each block live through the last subtraction in the vertical filter.
// Even a single emitting pixel contributes at its original position.
static inline __attribute__((always_inline)) void film_source(
    struct film *f, unsigned y, unsigned w, const uint32_t *packed, const int16_t *l, const int16_t *r)
{
    uint8_t *out = f->source[y % FILM_ROWS];
    for (unsigned x = 0; x < w; x += FILM_BLOCK) {
        unsigned end = x + FILM_BLOCK < w ? x + FILM_BLOCK : w;
        if (packed && ((f->shield[y / 64][x / 64] & 2) ||
                       (end - x == FILM_BLOCK && film_dark(packed + x / 2)))) {
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
            for (unsigned i = 0; i < FILM_BLOCK; i += 4) *(kz_pair *)(out + x + i) = 0;
            continue;
        }
        unsigned any = 0;
        for (unsigned i = x; i < end; i += 2) {
            uint32_t pair = packed ? packed[i / 2] : 0;
            int cr = packed ? (int)(pair >> 24) - 128 : r[i / 2] >> 1;
            unsigned warm = cr > 0 ? cr : 0;
            unsigned a = packed ? pair & 255 : (unsigned)(l[i] + 256) >> 1;
            unsigned b = packed ? pair >> 8 & 255 : (unsigned)(l[i + 1] + 256) >> 1;
            unsigned one = f->light[a + warm], two = f->light[b + warm];
            out[i] = one;
            out[i + 1] = two;
            any |= one | two;
        }
        if (end < x + FILM_BLOCK)
            for (unsigned i = end; i < x + FILM_BLOCK; i++) out[i] = 0;
        if (any) f->until[x / FILM_BLOCK] = y + FILM_GLOW + 3;
    }
}

// The second difference of a triangular kernel is three taps. Accumulate
// twice along each axis at native pixel spacing. No preview or resampling.
static void film_vertical(struct film *f, struct film_tent *t, int y, int h, int radius)
{
    y--;  // Integrating the second difference twice advances the result one sample.
    const uint8_t *a = y + radius < h ? f->source[(y + radius) % FILM_ROWS] : f->zero;
    const uint8_t *b = y >= 0 ? f->source[y % FILM_ROWS] : f->zero;
    const uint8_t *c = y >= radius ? f->source[(y - radius) % FILM_ROWS] : f->zero;
    unsigned end = f->active.end;
    for (unsigned i = f->active.first; i < end; i++) {
        t->slope[i] += a[i] - 2 * b[i] + c[i];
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
    return y < 0 || y >= h ? f->zero : f->source[y % FILM_ROWS];
}

static void film_outer(struct film *f, int y, int h)
{
    const uint8_t *a = film_at(f, y + 62, h), *b = film_at(f, y + 30, h);
    const uint8_t *c = film_at(f, y - 2, h), *d = film_at(f, y - 34, h), *e = film_at(f, y - 66, h);
    unsigned end = f->active.end;
    for (unsigned i = f->active.first; i < end; i++) {
        f->third[i] += a[i] + e[i] + 6 * c[i]
                       - 4 * (b[i] + d[i]);
        f->second[i] += f->third[i];
        f->glow.slope[i] += f->second[i];
        f->glow.sum[FILM_GLOW + 2 + i] += f->glow.slope[i];
    }
}

static void film_line(struct film *f, int y, int h)
{
    f->runs = 0;
    for (unsigned block = 0; block < FILM_COLS;) {
        if (f->until[block] <= y) { block++; continue; }
        unsigned x = block * FILM_BLOCK;
        do { block++; } while (block < FILM_COLS && f->until[block] > y);
        unsigned end = block * FILM_BLOCK;
        f->active = (struct film_range){x, end};
        if (!y) {
            for (int i = 1 - FILM_GLOW; i < 0; i++) {
                film_outer(f, i, h);
                if (i > -FILM_RIM) film_vertical(f, &f->rim, i, h, FILM_RIM);
            }
        }
        film_outer(f, y, h);
        film_vertical(f, &f->rim, y, h, FILM_RIM);
        // Merge intersecting horizontal footprints, leaving exact zero gaps.
        if (f->runs && x <= f->run[f->runs - 1].end + 2 * FILM_GLOW)
            f->run[f->runs - 1].end = end;
        else f->run[f->runs++] = f->active;
    }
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
static inline __attribute__((always_inline)) void film_run(const struct film *f, struct film_range range, unsigned w,
                                                           uint32_t *packed, int16_t *l, int16_t *b, int16_t *r)
{
    unsigned start = range.first > FILM_GLOW ? range.first - FILM_GLOW : 0;
    if (w > range.end + FILM_GLOW) w = range.end + FILM_GLOW;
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
    // Keep the two horizontal recurrences separate from compositing so
    // their running sums stay in registers on the Cortex-R4.
    uint16_t scatter[128], near[128];
    for (unsigned x = start; x < w; x += 128) {
        unsigned count = w - x < 128 ? w - x : 128;
        for (unsigned k = 0; k < count; k++) {
            const int32_t *p = z + x + k;
            third += (p[62] >> 16) + (p[-66] >> 16) + 6 * (p[-2] >> 16)
                     - 4 * ((p[30] >> 16) + (p[-34] >> 16));
            second += third;
            glow.sum += (uint32_t)(glow.slope += second);
            scatter[k] = f->scatter[glow.sum >> 20];
        }
        for (unsigned k = 0; k < count; k++)
            near[k] = (film_step(&rim, a + x + k, FILM_RIM) >> 12) * f->strength;
        for (unsigned k = 0; k < count; k += 2) {
            unsigned i = x + k;
            if (!(near[k] | near[k + 1] | scatter[k] | scatter[k + 1])) continue;
            unsigned first = packed ? packed[i / 2] & 255 : (unsigned)(l[i] + 256) >> 1;
            unsigned last = packed ? packed[i / 2] >> 8 & 255 : (unsigned)(l[i + 1] + 256) >> 1;
            uint32_t halo[2] = {film_glow(near[k], scatter[k], first), film_glow(near[k + 1], scatter[k + 1], last)};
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
}

static inline __attribute__((always_inline)) void film_spill(const struct film *f, unsigned w,
                                                           uint32_t *packed, int16_t *l, int16_t *b, int16_t *r)
{
    for (unsigned i = 0; i < f->runs; i++) film_run(f, f->run[i], w, packed, l, b, r);
}

static uint32_t film_row(const struct film *f, unsigned y)
{
    uint32_t random = film_random(f->seed + (y >> 1) * 2246822519u);
    random = (random ^ (random >> 16)) * 0x85ebca6bu;
    return random;
}

// All frame widths are multiples of 16 pixels, so each group has four complete stamps.
static __attribute__((noinline)) void film_packed(const struct film *f, uint32_t *p, unsigned y, unsigned w)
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
