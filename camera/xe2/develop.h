#ifndef KAIZEN_XE2_DEVELOP_H
#define KAIZEN_XE2_DEVELOP_H
#include "color.h"
#include "xtrans.h"
#include "../media/pairs.h"

// One line of the mosaic to brightness and color differences for a JPEG, twice their
// value, with the same neighbors and arithmetic as kz_xtrans_rgb() and look_pixel().
struct kz_develop {
    int32_t gain[3][3];         // of red, green and blue, for the sum of one, two or three samples
    // The look's matrix by rows: the first two factors as a pair, then the last. A fourth row
    // counts the colors for the level of light. The second set is for red and blue exchanged.
    struct develop_matrix { uint32_t two[4]; int32_t last[4]; } light[2];
    int32_t blue[2], red[2];    // a pair's chroma from its own color and its brightness
    int16_t part[3][1024];      // what each color adds to the brightness after the tone curve, 256 a level
    uint8_t curve[1024];        // as look_curve() makes it
    uint16_t lift[1024];        // as look_lift() makes it
    bool lifted;                // or all of that is 1
};

static void develop_start(struct kz_develop *d, const struct look *look, unsigned stops, const uint16_t gains[3])
{
    for (unsigned c = 0; c < 3; c++) {
        int32_t gain = gains[c] > 8191 ? 8191 : gains[c];   // or white overflows below
        d->gain[c][0] = gain * 16;
        d->gain[c][1] = gain * 8;
        d->gain[c][2] = gain * 16 / 3;
    }
    for (unsigned i = 0; i < 3; i++) {
        const int16_t *m = look->light + 3 * i;
        d->light[0].two[i] = pair_make((uint32_t)m[0], (uint32_t)m[1]);
        d->light[0].last[i] = m[2];
        d->light[1].two[i] = pair_make((uint32_t)m[2], (uint32_t)m[1]);
        d->light[1].last[i] = m[0];
    }
    d->light[0].two[3] = pair_make(3, 7);
    d->light[0].last[3] = 6;
    d->light[1].two[3] = pair_make(6, 7);
    d->light[1].last[3] = 3;
    look_lift(look_lifts[stops], d->lift);
    d->lifted = stops != 0;
    look_curve(look, d->curve);
    static const int16_t weights[3] = { 306, 601, 117 };        // of 1024, as in look_pixel()
    for (unsigned c = 0; c < 3; c++)
        for (unsigned i = 0; i < 1024; i++)
            d->part[c][i] = (int16_t)(((d->curve[i] - 128) * weights[c] + 2) >> 2);
    // JPEG's chroma is 0.5 / (1 - weight) of the difference, times the look's own factor. For
    // twice the mean of two pixels from the sums of their parts, in 1 / 2^32.
    int32_t blue = (int32_t)(look->words[LOOK_WORDS - 1] & 0x1fff), red = (int32_t)(look->words[LOOK_WORDS - 2] & 0x1fff);
    d->blue[1] = blue * 9248;                                   // 2^32 / 256 * 0.56445 / 1024
    d->red[1] = red * 11680;
    d->blue[0] = blue * 80940;                                  // that times 1024 / 117
    d->red[0] = red * 39086;
}

static inline int develop_light(uint32_t sum, int32_t gain)
{
    int v = (int)sum * gain >> 14;
    return v < 0 ? 0 : v > 4095 ? 4095 : v;     // one instruction
}
static inline int develop_lifted(int v, int gain)
{
    v = v * gain >> 9;
    return v > 4095 ? 4095 : v;
}
static inline unsigned develop_index(int x)
{
    x >>= 12;
    return x < 0 ? 0 : x > 1023 ? 1023 : (unsigned)x;
}

// One pixel. p, g and q are sums of samples, and p is red or blue as the caller has it.
struct develop_colors { const int32_t *p, *g, *q; const struct develop_matrix *light; };
static inline __attribute__((always_inline)) int develop_pixel(
    const struct kz_develop *d, const struct develop_colors *c, bool lifted, int sum[3],
    uint32_t p, unsigned pn, uint32_t g, unsigned gn, uint32_t q, unsigned qn)
{
    int one = develop_light(p, c->p[pn - 1]), green_light = develop_light(g, c->g[gn - 1]);
    uint32_t two = pair_make((uint32_t)one, (uint32_t)green_light);
    int last = develop_light(q, c->q[qn - 1]);
    const struct develop_matrix *m = c->light;
    if (lifted) {
        int gain = d->lift[(pair_dot(two, m->two[3]) + last * m->last[3]) >> 6];
        two = pair_make((uint32_t)develop_lifted(one, gain), (uint32_t)develop_lifted(green_light, gain));
        last = develop_lifted(last, gain);
    }
    int red = d->part[0][develop_index(pair_dot(two, m->two[0]) + last * m->last[0])];
    int green = d->part[1][develop_index(pair_dot(two, m->two[1]) + last * m->last[1])];
    int blue = d->part[2][develop_index(pair_dot(two, m->two[2]) + last * m->last[2])];
    int gray = red + green + blue;
    sum[0] += red;
    sum[1] += gray;
    sum[2] += blue;
    return gray >> 7;
}
static inline int develop_chroma(int own, int gray, const int32_t factor[2])
{
    // Rounded once, so that gray has none at all.
    int v = (int)(((int64_t)own * factor[0] - (int64_t)gray * factor[1] + 0x80000000) >> 32);
    return v < -256 ? -256 : v > 255 ? 255 : v;
}

// `in` is the line's first sample, at a column that is a multiple of six. `y` counts
// from the sensor's first row, `count` is a multiple of six. Reads one sample around.
static inline __attribute__((always_inline)) void develop_line(
    const struct kz_develop *d, bool lifted, const uint16_t *in, unsigned pitch, unsigned y,
    unsigned count, int16_t *luma, int16_t *blue, int16_t *red)
{
    // Every third pixel and every third line red and blue change places.
    unsigned odd = y / 3 & 1;
    const struct develop_colors colors[2] = { { d->gain[0], d->gain[1], d->gain[2], &d->light[0] },
                                              { d->gain[2], d->gain[1], d->gain[0], &d->light[1] } };
    const struct develop_colors *one = &colors[odd], *two = &colors[!odd];
    const uint16_t *up = in - pitch, *down = in + pitch, *end = in + count;
    int sum[3] = { 0, 0, 0 };
#define PIXEL(c, i, p, pn, g, gn, q, qn) \
    luma[i] = (int16_t)develop_pixel(d, c, lifted, sum, p, pn, g, gn, q, qn);
#define PAIR(n) \
    blue[n] = (int16_t)develop_chroma(sum[2], sum[1], d->blue); \
    red[n] = (int16_t)develop_chroma(sum[0], sum[1], d->red); \
    sum[0] = sum[1] = sum[2] = 0;
#define SIX(X0, X1, X2) \
    for (; in < end; in += 6, up += 6, down += 6, luma += 6, blue += 3, red += 3) { \
        X0(one, 0) X1(one, 1) PAIR(0) X2(one, 2) X0(two, 3) PAIR(1) X1(two, 4) X2(two, 5) PAIR(2) }
#define A0(c, i) PIXEL(c, i, in[i - 1], 1, in[i], 1, up[i], 1)
#define A1(c, i) PIXEL(c, i, up[i], 1, in[i], 1, in[i + 1], 1)
#define A2(c, i) PIXEL(c, i, down[i], 1, (uint32_t)up[i] + in[i - 1] + in[i + 1], 3, in[i], 1)
#define B0(c, i) PIXEL(c, i, down[i], 1, in[i], 1, in[i - 1], 1)
#define B1(c, i) PIXEL(c, i, in[i + 1], 1, in[i], 1, down[i], 1)
#define B2(c, i) PIXEL(c, i, in[i], 1, (uint32_t)down[i] + in[i - 1] + in[i + 1], 3, up[i], 1)
#define C0(c, i) PIXEL(c, i, in[i], 1, (uint32_t)up[i] + in[i - 1] + down[i], 3, in[i + 1], 1)
#define C1(c, i) PIXEL(c, i, in[i - 1], 1, (uint32_t)up[i] + in[i + 1] + down[i], 3, in[i], 1)
#define C2(c, i) PIXEL(c, i, (uint32_t)up[i] + down[i], 2, in[i], 1, (uint32_t)in[i - 1] + in[i + 1], 2)
    if (y % 3 == 0) SIX(A0, A1, A2)
    else if (y % 3 == 1) SIX(B0, B1, B2)
    else SIX(C0, C1, C2)
#undef PIXEL
#undef PAIR
#undef SIX
}
static void develop_row(const struct kz_develop *d, const uint16_t *in, unsigned pitch, unsigned y,
                        unsigned count, int16_t *luma, int16_t *blue, int16_t *red)
{
    if (d->lifted) develop_line(d, true, in, pitch, y, count, luma, blue, red);
    else develop_line(d, false, in, pitch, y, count, luma, blue, red);
}

// kz_xtrans_cell() for a cell whose row and column are multiples of six, several times faster.
static inline void develop_cell(const uint16_t *a, unsigned pitch, const uint16_t gains[3], int rgb[3])
{
    const uint16_t *b = a + pitch, *c = b + pitch, *d = c + pitch, *e = d + pitch, *f = e + pitch;
    unsigned red = a[5] + b[2] + c[0] + c[4] + d[2] + e[5] + f[1] + f[3];
    unsigned blue = a[2] + b[5] + c[1] + c[3] + d[5] + e[2] + f[0] + f[4];
    unsigned green = a[0] + a[1] + a[3] + a[4] + b[0] + b[1] + b[3] + b[4] + c[2] + c[5] +
                     d[0] + d[1] + d[3] + d[4] + e[0] + e[1] + e[3] + e[4] + f[2] + f[5];
    rgb[0] = kz_balance((red + 4) / 8, gains[0]);
    rgb[1] = kz_balance((green + 10) / 20, gains[1]);
    rgb[2] = kz_balance((blue + 4) / 8, gains[2]);
}
#endif
