#ifndef KAIZEN_XE2_BALANCE_H
#define KAIZEN_XE2_BALANCE_H
// The color of a scene's light, from points of it. Daylight and lamps lie on one line, from bluish to
// reddish, and some lamps are greener than that. A point near that line can be something white or
// gray and counts, any other is colored itself. Without much that counts, the light is the usual one. Gains are in 1/256 of a stop, more
// than BALANCE_RED and BALANCE_BLUE for red and blue.
#include "meter.h"

enum { BALANCE_RED = METER_RED, BALANCE_BLUE = METER_BLUE, BALANCE_GREEN = METER_GREEN,         // Fuji's for its first picture
       BALANCE_COOL_RED = 100, BALANCE_COOL_BLUE = -156,        // the line starts at 7500 K. It ends at 2500 K
       BALANCE_ALONG_RED = -165, BALANCE_ALONG_BLUE = 196,      // its direction, 256 long
       BALANCE_LENGTH = 452, BALANCE_ENDS = 38, BALANCE_GREENER = 141, BALANCE_PINKER = 102,
       BALANCE_USUAL = 4660 };                                  // the usual light counts like so many bright points of 256

struct balance {
    int32_t red, blue;
    uint32_t weight;
};

// 12-bit linear light as the picture shows it with these gains. Up to 4000 points.
static inline void balance_point(struct balance *b, const int *scene, int red, int blue)
{
    int green = scene[1], log = meter_log((uint32_t)green + 8);
    red += log - meter_log((uint32_t)scene[0] + 8);
    blue += log - meter_log((uint32_t)scene[2] + 8);
    int x = red - BALANCE_COOL_RED, y = blue - BALANCE_COOL_BLUE;
    int along = (x * BALANCE_ALONG_RED + y * BALANCE_ALONG_BLUE) >> 8;
    int beside = (x * BALANCE_ALONG_BLUE - y * BALANCE_ALONG_RED) >> 8;
    if (green < 80 || along < -BALANCE_ENDS || along > BALANCE_LENGTH + BALANCE_ENDS ||
        beside >= BALANCE_GREENER || beside <= -BALANCE_PINKER)
        return;
    int near = 256 - (beside * beside * (beside < 0 ? (1 << 24) / (BALANCE_PINKER * BALANCE_PINKER)
                                                     : (1 << 24) / (BALANCE_GREENER * BALANCE_GREENER)) >> 16);
    int weight = (green > 2047 ? 256 : green >> 3) * (near * near >> 8) >> 8;
    b->red += red * weight;
    b->blue += blue * weight;
    b->weight += (uint32_t)weight;
}

static inline int balance_mean(int32_t sum, uint32_t weight)
{
    uint32_t left = (uint32_t)(sum < 0 ? -sum : sum), mean = 0;
    weight += BALANCE_USUAL;
    for (int bit = 9; bit >= 0; bit--)
        if (left >> bit >= weight) {
            left -= weight << bit;
            mean |= 1u << bit;
        }
    return sum < 0 ? -(int)mean : (int)mean;
}
#endif
