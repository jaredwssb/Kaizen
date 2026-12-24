#ifndef KAIZEN_XE2_REPAIR_H
#define KAIZEN_XE2_REPAIR_H
// Some pixels of a sensor are always wrong, and others of the X-E2's measure the focus. The
// factory listed both in Fuji's calibration data: three sets for ranges of ISO and shutter
// speed, each with a list for the left of a seam and one for the right.
#include "../media/dng.h"

enum { REPAIR_LISTS = 4, REPAIR_LEFT = 4 /* samples in front of the lists' column 0 */, REPAIR_BITS = 34 };
struct repair {
    const uint32_t *list;       // bits from the lowest: 13 for the column, 3, 12 for the row, 6
    uint32_t count, left, mode; // left: the column of the photo where the list's columns start
};

// Is the shutter faster than `limit`, in tenths of a stop from 1 s? The two ends are never and always.
static bool repair_faster(const uint32_t time[2], uint8_t limit)
{
    static const uint16_t tenth[10] = { 1024, 1097, 1176, 1261, 1351, 1448, 1552, 1663, 1783, 1911 };
    if (limit == 0x7f || limit == 0x80) return limit == 0x80;
    unsigned up = (unsigned)((int8_t)limit + 130), stops = 0;
    for (; up >= 10; up -= 10) stops++;
    return (uint64_t)time[1] << (10 + 13) > (uint64_t)time[0] * tenth[up] << stops;
}

// The lists for a photo, none to REPAIR_LISTS. `step` is its ISO in stops from 200.
static unsigned repair_plan(const uint8_t *data, const struct kz_dng *photo, unsigned step, struct repair plan[REPAIR_LISTS])
{
    static const struct { uint32_t list[3], counts; uint8_t on, mode; } kinds[2] = {
        { { 0x76800, 0x11c840, 0x2bb8e0 }, 0x28e0, 1 << 2, 1 },     // the wrong ones
        { { 0x3b4940, 0x3b8ba8, 0x3c31b0 }, 0x28f2, 1 << 3, 3 },    // those for the focus
    };
    const uint8_t *limit = data + 0x25c0 + 1 + step;    // 11 each, the first for less than ISO 160
    uint32_t seam = data[0x2906] | (uint32_t)data[0x2907] << 8;
    unsigned n = 0;
    if (seam < KZ_RAW_W / 4 || seam >= KZ_RAW_W || repair_faster(photo->time, limit[0])) return 0;
    unsigned set = repair_faster(photo->time, limit[11]) ? 0 : repair_faster(photo->time, limit[22]) ? 1 : 2;
    for (unsigned k = 0; k < 2; k++) {
        const uint8_t *counts = data + kinds[k].counts + 6 * set, *list = data + kinds[k].list[set];
        if (!(data[0xb4] & kinds[k].on)) continue;
        for (unsigned side = 0; side < 2; side++, counts += 3) {
            uint32_t count = counts[0] | (uint32_t)counts[1] << 8 | (uint32_t)counts[2] << 16;
            if (count >= 0x40000) break;                // more than the hardware takes
            if (count) plan[n++] = (struct repair){ (const uint32_t *)(const void *)list, count, side ? seam : 0,
                                                    data[0xc9] & kinds[k].on ? 4u : kinds[k].mode };
            list += (count * REPAIR_BITS + 63) / 64 * 8;
        }
    }
    return n;
}

// Without the hardware: each gets the middle value of the samples with its color around it.
static void repair_samples(uint16_t *mosaic, const struct repair *r)
{
    for (uint32_t i = 0, bit = 0; i < r->count; i++, bit += REPAIR_BITS) {
        const uint32_t *from = r->list + bit / 32;
        unsigned shift = bit % 32, n = 0;
        uint32_t site = from[0] >> shift | (shift > 3 ? from[1] << (32 - shift) : 0);
        int x = (int)(REPAIR_LEFT + r->left + (site & 0x1fff)), y = site >> 17 & 0xfff;
        uint16_t near[8];
        if (x >= KZ_RAW_W || y >= KZ_RAW_H) continue;
        for (int v = y - 6; v <= y + 6; v += 6)
            for (int u = x - 6; u <= x + 6; u += 6) {
                if ((u == x && v == y) || u < KZ_RAW_LEFT || u >= KZ_RAW_RIGHT || v < 0 || v >= KZ_RAW_BOTTOM) continue;
                uint16_t sample = mosaic[v * KZ_RAW_W + u];
                unsigned to = n++;
                for (; to && near[to - 1] > sample; to--) near[to] = near[to - 1];
                near[to] = sample;
            }
        if (n) mosaic[y * KZ_RAW_W + x] = (uint16_t)((near[(n - 1) / 2] + near[n / 2]) / 2);
    }
}
#endif
