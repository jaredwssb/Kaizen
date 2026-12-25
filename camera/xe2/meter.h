#ifndef KAIZEN_XE2_METER_H
#define KAIZEN_XE2_METER_H
// How bright a scene is, from its finished picture. Each level of the picture stands for the
// light behind it, so the look and its dynamic range do not matter.
//
// The rule is the one of Fuji's software 4.11 for its usual metering. It looks at 16 by 16 fields and finds the light
// that has to become a middle gray, so that their tones come to METER_TONE. The middle counts most, and even more
// if it is much darker or brighter than the rest. A scene with hardly any color or contrast gets more light, as
// snow or a white wall needs it, and one full of leaves gets less. In the emulator the light it finds for
// 73 scenes is within 0.06 stops of Fuji's own.
#include "color.h"

enum { METER_STOP = 256,        // everything here is in such parts of a stop
       METER_SIDE = 16,         // fields
       METER_ROWS = 2 * METER_SIDE, METER_COLUMNS = 3 * METER_SIDE,      // points of the picture
       METER_LEFT = 28, METER_TOP = 26, METER_STEP = 14,        // where they are, of 720 by 480. Fuji's fields leave as much out
       METER_AIM = 2232,        // the logarithm of that middle gray in the picture, of 4096
       METER_BRIGHT = 2145,     // of the light of a line at gain 1, for a field of 0 on Fuji's scale
       METER_TONE = 118, METER_USUAL = 2222 /* the logarithm of the gray that has this tone if the scene is even */ };

// The logarithm of a positive number, and a number times 2 ^ stops. Both within a 60th of a stop.
static inline int meter_log(uint32_t v)
{
    int whole = 31 - __builtin_clz(v), part = (int)(v << (31 - whole) >> 23 & 255);
    return whole * METER_STOP + part + (part * (256 - part) * 88 >> 16);
}
static inline uint32_t meter_times(uint32_t v, int stops)      // v up to 2 ^ 23
{
    int part = stops & 255, whole = (stops - part) / 256;
    v = v * (uint32_t)(256 + part - (part * (256 - part) * 88 >> 16)) >> 8;
    return whole >= 0 ? v << whole : v >> -whole;
}

// A tone of 255 for each half stop of light, and back, in 1/16 of a tone. The highest is all that the sensor can take.
static const uint8_t meter_tones[26] = { 0, 0, 0, 0, 0, 1, 1, 2, 3, 4, 7, 11, 19, 30, 46, 65, 86, 109, 133, 158, 183, 207, 230, 246, 255, 255 };
static inline int meter_tone(int light)
{
    int i = light >> 7, part = light & 127;
    return light < 0 ? 0 : i > 24 ? 255 : meter_tones[i] + (((meter_tones[i + 1] - meter_tones[i]) * part + 64) >> 7);
}
static inline int meter_light(int tone16)
{
    int i = 6;
    while (i < 24 && 16 * meter_tones[i] <= tone16) i++;
    int from = 16 * meter_tones[i - 1], to = 16 * meter_tones[i];
    return (i - 1) * 128 + (tone16 <= from ? 0 : (int)divide((uint32_t)(tone16 - from) * 128, (uint32_t)(to - from)));
}

// y0 up to x0, y1 from x1, and a line between them.
static inline int meter_line(int x, int x0, int x1, int y0, int y1)
{
    if (x <= x0) return y0;
    if (x >= x1) return y1;
    int most = y1 < y0 ? y0 - y1 : y1 - y0, part = (int)divide((uint32_t)(most * (x - x0)), (uint32_t)(x1 - x0));
    return y1 < y0 ? y0 - part : y0 + part;
}

struct meter {
    uint32_t row[METER_SIDE][3], all, middle;           // the fields of this row so far, and all light
    int16_t fields[METER_SIDE * METER_SIDE][4];         // red, green, blue and all of it, as logarithms
};

// The points come row by row, each with the light in it, up to 4095. Start with an empty meter.
static inline void meter_point(struct meter *m, unsigned x, const int *light)
{
    for (int i = 0; i < 3; i++) m->row[x][i] += (uint32_t)light[i];
}
// After each row of points. The weights tell how bright a color is, and are 256 for a gray in daylight. As in Fuji's
// software, that does not change with the white balance, which `red`, `green` and `blue` are: the gains of the picture.
enum { METER_RED = 560, METER_GREEN = 302, METER_BLUE = 559 };          // the usual ones, for daylight
static inline void meter_weights(uint16_t weights[3], uint32_t red, uint32_t green, uint32_t blue)
{
    uint32_t part = divide(green << 16, METER_GREEN);
    weights[0] = (uint16_t)(77 * divide(METER_RED * part, red) >> 16);
    weights[1] = 151;
    weights[2] = (uint16_t)(28 * divide(METER_BLUE * part, blue) >> 16);
}
static inline void meter_row(struct meter *m, unsigned row, const uint16_t weights[3])
{
    enum { ROWS = METER_ROWS / METER_SIDE, POINTS = ROWS * (METER_COLUMNS / METER_SIDE) };
    if (row % ROWS != ROWS - 1) return;
    unsigned y = row / ROWS;
    for (unsigned x = 0; x < METER_SIDE; x++) {
        int16_t *log = m->fields[y * METER_SIDE + x];
        uint32_t *light = m->row[x], all = (weights[0] * light[0] + weights[1] * light[1] + weights[2] * light[2]) >> 8;
        m->all += all;
        if (y - 7 < 2 && x - 7 < 2) m->middle += all;
        for (int i = 0; i < 3; i++) log[i] = (int16_t)(meter_log(light[i] + 1) - meter_log(POINTS));
        log[3] = (int16_t)(meter_log(all + 1) - meter_log(POINTS));
        light[0] = light[1] = light[2] = 0;
    }
}

// How much a field counts: less the farther it is from the four in the middle.
static inline int meter_weight(int row, int column)
{
    static const uint8_t weights[7] = { 20, 14, 12, 10, 8, 6, 4 };
    int x = column < 7 ? 7 - column : column > 8 ? column - 8 : 0, y = row < 7 ? 7 - row : row > 8 ? row - 8 : 0, n = 0;
    while (n < 6 && (n + 1) * (n + 1) <= x * x + y * y) n++;
    return weights[n];
}

// The logarithm of the light that is to become middle gray. `bright` is what a field of 0 has on Fuji's scale. Without
// `colored` the picture does not tell colors.
static inline int meter_choose(const struct meter *m, int bright, int colored)
{
    enum { FIELDS = METER_SIDE * METER_SIDE, POINTS = METER_ROWS * METER_COLUMNS };
    static const int16_t stops[] = { 0, 640, 1024, 1280, 1792 };        // 0, 2.5, 4, 5 and 7 on that scale
    int even = meter_log(m->all + 1) - meter_log(POINTS), middle = meter_log(m->middle + 1) - meter_log(POINTS / FIELDS * 4);
    int logs = 0, tones = 0, contrast = 0, grays = 0, greens = 0;
    for (int i = 0; i < FIELDS; i++) {
        const int16_t *f = m->fields[i];
        logs += f[3];
        tones += meter_tone(f[3] - even + METER_USUAL);
        if (!colored) continue;
        int red = meter_tone(f[0] - even + METER_USUAL), green = meter_tone(f[1] - even + METER_USUAL), blue = meter_tone(f[2] - even + METER_USUAL);
        int most = red > green ? red : green, least = red < green ? red : green;
        if (blue > most) most = blue;
        if (blue < least) least = blue;
        int color = most - least;
        if (most >= 2 && most <= 175 && 255 * color >= 15 * most &&
            (red == most ? 12 * (green - blue) >= 11 * color : green == most && 6 * (blue - red) <= 5 * color)) greens++;
        else if (255 * color < 26 * most || !color) grays++;
    }
    for (int i = 0; i < FIELDS; i++) {
        int more = meter_tone(m->fields[i][3] - even + METER_USUAL) - tones / FIELDS;
        contrast += more < 0 ? -more : more;
    }
    contrast /= FIELDS;
    // In dim light the mean of the stops counts, in bright light that of the light itself.
    int mean = logs / FIELDS, usual = mean + ((even - mean) * meter_line(mean + bright, stops[1], stops[3], 0, 256) >> 8);
    int more = meter_line(contrast, 20, 50, 30, 0) * meter_line(usual + bright, stops[0], stops[2], 0, 64) * meter_line(grays, 50, 200, 0, 64) >> 12;
    int less = meter_line(contrast, 20, 35, 60, 100) * meter_line(usual + bright, stops[0], stops[4], 0, 64) * meter_line(greens, 50, 180, 0, 20) >> 6;
    int tone = METER_TONE + more - (int)divide((uint32_t)less, 100);
    int extra = middle < usual ? meter_line(usual - middle, 128, 512, 0, 64) : meter_line(middle - usual, 128, 896, 0, 64);
    int light = even;
    for (int again = 0; again < 2; again++) {
        uint32_t sum = 0, weights = 0;
        for (int i = 0; i < FIELDS; i++) {
            int weight = meter_weight(i / METER_SIDE, i % METER_SIDE);
            if (weight == 20) weight += extra;
            weights += (uint32_t)weight;
            sum += (uint32_t)(weight * meter_tone(m->fields[i][3] - light + METER_USUAL));
        }
        light += meter_light((int)divide(16 * sum, weights)) - meter_light(16 * tone);
    }
    return light;
}

// The light, 0 to 4095, behind each level of a picture with this tone curve. `lift` is its dynamic range: the gain by
// level. A level that several steps of light have stands for the one in their middle.
static inline void meter_film(uint16_t light[256], const uint8_t *curve, const uint32_t *lift)
{
    static const uint8_t width[7] = { 4, 4, 5, 6, 7, 8, 9 };    // of the segments of `lift`, powers of 2
    int segment = 0, from = 0, first = 0, level = 0;
    for (int at = 0; at <= 1024; at++) {
        int shown = 1024;
        if (at < 1024) {
            while (at >= from + (1 << width[segment])) from += 1 << width[segment++];
            shown = at * look_bezier(lift, segment, (at - from) << (9 - width[segment])) >> 9;
        }
        int now = at == 1024 ? 256 : curve[shown > 1023 ? 1023 : shown];
        if (now <= level) continue;
        light[level++] = (uint16_t)(2 * (first + at));
        for (; level < now; level++) light[level] = (uint16_t)(at ? 4 * at - 1 : 0);        // no step has these
        first = at;
    }
    while (level < 256) light[level++] = 4095;
}
#endif
