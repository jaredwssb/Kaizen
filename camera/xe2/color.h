#ifndef KAIZEN_XE2_COLOR_H
#define KAIZEN_XE2_COLOR_H
#include <stdint.h>
#include "looks.h"

/* The 8-bit level for each of 1024 steps of light: Bezier segments, as the hardware does them. */
static void look_curve(const struct look *k, uint8_t *out)
{
    static const uint8_t width[9] = { 4, 4, 5, 6, 7, 7, 7, 8, 8 };      /* powers of 2 */
    const uint32_t *w = k->words + LOOK_MATRIX;
#define POINT(i) ((int)(w[(i) / 2] >> ((i) & 1 ? 16 : 0) & 0x3fff))
    for (int s = 0; s < 9; s++)
        for (int i = 0; i < 1 << width[s]; i++) {
            int p[4], t = i << (9 - width[s]);
            for (int j = 0; j < 4; j++) p[j] = POINT(3 * s + j);
            for (int n = 3; n; n--)
                for (int j = 0; j < n; j++) p[j] += (p[j + 1] - p[j]) * t >> 9;
            *out++ = p[0] >> 6;
        }
#undef POINT
}

static int look_part(const int16_t *m, const int *v)
{
    int x = (m[0] * v[0] + m[1] * v[1] + m[2] * v[2]) >> 10;
    return x < 0 ? 0 : x > 4095 ? 4095 : x;
}
static uint32_t look_byte(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

// White-balanced 12-bit linear RGB to packed RGBA. The matrix includes warmth.
static uint32_t look_pixel(const struct look *k, const uint8_t *curve, const int *scene)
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
