#ifndef KAIZEN_XE2_COLOR_H
#define KAIZEN_XE2_COLOR_H
#include <stdint.h>
#include "looks.h"

/* Bezier segments, as the hardware does them. `t` is the place in segment `s`, of 512. */
static int look_bezier(const uint32_t *points, int s, int t)
{
    int p[4];
    for (int j = 0; j < 4; j++) p[j] = (int)(points[(3 * s + j) / 2] >> ((3 * s + j) & 1 ? 16 : 0) & 0x3fff);
    for (int n = 3; n; n--)
        for (int j = 0; j < n; j++) p[j] += (p[j + 1] - p[j]) * t >> 9;
    return p[0];
}

/* The 8-bit level for each of 1024 steps of light. */
static inline void look_curve(const struct look *k, uint8_t *out)
{
    static const uint8_t width[9] = { 4, 4, 5, 6, 7, 7, 7, 8, 8 };      /* powers of 2 */
    for (int s = 0; s < 9; s++)
        for (int i = 0; i < 1 << width[s]; i++)
            *out++ = (uint8_t)(look_bezier(k->words + LOOK_MATRIX, s, i << (9 - width[s])) >> 6);
}

/* The gain for each of 1024 levels of light, 512 is 1, from one of look_lifts. */
static inline void look_lift(const uint32_t *points, uint16_t *out)
{
    static const uint8_t width[7] = { 4, 4, 5, 6, 7, 8, 9 };
    for (int s = 0; s < 7; s++)
        for (int i = 0; i < 1 << width[s]; i++) *out++ = (uint16_t)look_bezier(points, s, i << (9 - width[s]));
}

// White-balanced 12-bit linear RGB, before look_pixel(). The scene is a stop or two brighter than
// that, and its highlights still fit.
static inline void look_lifted(const uint16_t *lift, int *scene)
{
    int gain = lift[(3 * scene[0] + 7 * scene[1] + 6 * scene[2]) >> 6];
    for (int i = 0; i < 3; i++) {
        int v = scene[i] * gain >> 9;
        scene[i] = v > 4095 ? 4095 : v;
    }
}

static int look_part(const int16_t *m, const int *v)
{
    int x = (m[0] * v[0] + m[1] * v[1] + m[2] * v[2]) >> 10;
    return x < 0 ? 0 : x > 4095 ? 4095 : x;
}
static uint32_t look_byte(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

// White-balanced 12-bit linear RGB to packed RGBA. The matrix includes warmth.
static inline uint32_t look_pixel(const struct look *k, const uint8_t *curve, const int *scene)
{
    int r = curve[look_part(k->light, scene) >> 2];
    int g = curve[look_part(k->light + 3, scene) >> 2];
    int b = curve[look_part(k->light + 6, scene) >> 2];
    int gray = (306 * r + 601 * g + 117 * b) >> 10;
    int red = (r - gray) * (int)(k->words[LOOK_WORDS - 2] & 0x1fff) >> 10;
    int blue = (b - gray) * (int)(k->words[LOOK_WORDS - 1] & 0x1fff) >> 10;
    return 0xff000000 | look_byte(gray + blue) << 16 |
        look_byte(gray - ((521 * red + 199 * blue) >> 10)) << 8 | look_byte(gray + red);
}
#endif
