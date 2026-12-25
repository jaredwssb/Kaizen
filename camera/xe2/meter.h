#ifndef KAIZEN_XE2_METER_H
#define KAIZEN_XE2_METER_H
// How bright a scene is, from its finished picture. Each level of the picture stands for the
// light behind it, so the look and its dynamic range do not matter. The light counts in stops and
// the middle of the picture four times. In the emulator that comes to what Fuji's metering chooses:
// within a sixth of a stop for most of 32 photos, half a stop at worst.
#include "color.h"

enum { METER_STOP = 256,        // everything here is in such parts of a stop
       METER_DARK = 128,        // of 4096. What is darker than that hardly counts as darker
       METER_AIM = 2307,
       METER_ROWS = 30, METER_COLUMNS = 45, METER_POINTS = METER_ROWS * METER_COLUMNS + 3 * 16 * 23 };

static inline unsigned meter_weight(unsigned row, unsigned column)
{
    return row - 7 < 16 && column - 11 < 23 ? 4 : 1;
}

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

// The stops behind each level of a picture with this tone curve. `lift` and `times` are its dynamic
// range: the points for the gain by level, and how much more light it shows than the sensor gets.
// With exposure compensation the picture is to be so many thirds of a stop brighter than usual.
static inline void meter_film(uint16_t stops[256], const uint8_t *curve, const uint32_t *lift, uint32_t times, int thirds)
{
    static const uint8_t width[7] = { 4, 4, 5, 6, 7, 8, 9 };    // of the segments of `lift`, powers of 2
    int at = 0, segment = 0, from = 0, usual = thirds * METER_STOP / 3;
    for (int v = 0; v < 256; v++) {
        for (; at < 1023; at++) {
            while (at >= from + (1 << width[segment])) from += 1 << width[segment++];
            int shown = at * look_bezier(lift, segment, (at - from) << (9 - width[segment])) >> 9;
            if (curve[shown > 1023 ? 1023 : shown] >= v) break;
        }
        stops[v] = (uint16_t)meter_log((meter_times((uint32_t)(4 * at + 2) * times, -usual) >> 9) + METER_DARK);
    }
}
#endif
