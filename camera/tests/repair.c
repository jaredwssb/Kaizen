#include "xe2/repair.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static uint32_t factory[0x3d0000 / 4];
static uint16_t mosaic[KZ_RAW_H][KZ_RAW_W];

static void put(uint8_t *list, unsigned index, uint64_t record)
{
    for (unsigned i = 0, bit = index * REPAIR_BITS; i < REPAIR_BITS; i++, bit++)
        if (record >> i & 1) list[bit / 8] |= (uint8_t)(1 << bit % 8);
}
static uint64_t site(unsigned x, unsigned y) { return x | 5u << 13 | (uint64_t)y << 17 | 7ull << 30 | 1ull << 33; }

static void limits(void)
{
    const uint32_t slow[2] = {1, 1}, fast[2] = {792, 100000}, faster[2] = {790, 100000}, night[2] = {30, 1};
    assert(!repair_faster(slow, 0) && repair_faster(slow, 0xff) && !repair_faster(slow, 1));
    // 1 / 126 s is 69.8 tenths of a stop from a second.
    assert(repair_faster(fast, 69) && !repair_faster(fast, 70) && repair_faster(faster, 69) && !repair_faster(faster, 70));
    assert(repair_faster(night, (uint8_t)-50) && !repair_faster(night, (uint8_t)-49));
    assert(!repair_faster(fast, 0x7f) && repair_faster(night, 0x80));
}

int test_repair(void)
{
    uint8_t *data = (uint8_t *)factory;
    struct kz_dng photo = {.time = {1, 125}, .iso = 400};
    struct repair plan[REPAIR_LISTS];
    limits();

    // Factory data without a seam or without a set for this photo has no lists.
    assert(!repair_plan(data, &photo, 1, plan));
    data[0x2906] = 3660 & 255;
    data[0x2907] = 3660 >> 8;
    data[0xb4] = 0x3d;
    assert(!repair_plan(data, &photo, 1, plan));
    for (unsigned step = 0; step < 6; step++) {
        data[0x25c1 + step] = 0x7f;
        data[0x25cc + step] = step < 2 ? 60 : 0x7f;
        data[0x25d7 + step] = step < 4 ? 0x80 : 0x7f;
    }
    // Two lists of the first kind, the second of them on the next 8 bytes. Then one right of the seam.
    data[0x28e0] = 3;
    data[0x28e3] = 1;
    for (unsigned i = 0; i < 3; i++) put(data + 0x76800, i, site(100 + 7 * i, 200 + i));
    put(data + 0x76810, 0, site(10, 3000));
    data[0x28f5] = 2;
    put(data + 0x3b4940, 0, site(0, 0));
    put(data + 0x3b4940, 1, site(8191, 4095));      // outside
    assert(repair_plan(data, &photo, 1, plan) == 3);
    assert(plan[0].count == 3 && !plan[0].left && plan[0].mode == 1 && plan[0].list == factory + 0x76800 / 4);
    assert(plan[1].count == 1 && plan[1].left == 3660 && plan[1].mode == 1 && plan[1].list == plan[0].list + 4);
    assert(plan[2].count == 2 && plan[2].left == 3660 && plan[2].mode == 3 && plan[2].list == factory + 0x3b4940 / 4);
    data[0xc9] = 1 << 3;
    assert(repair_plan(data, &photo, 1, plan) == 3 && plan[1].mode == 1 && plan[2].mode == 4);
    data[0xb4] = 1 << 3;
    assert(repair_plan(data, &photo, 1, plan) == 1 && plan[0].mode == 4);
    data[0xb4] = 0x3d;

    // The other sets, for higher ISOs and slower shutter speeds.
    data[0x28e6] = 9;
    data[0x28ec] = 8;
    assert(repair_plan(data, &photo, 2, plan) == 1 && plan[0].count == 9 && plan[0].list == factory + 0x11c840 / 4);
    assert(repair_plan(data, &photo, 5, plan) == 1 && plan[0].count == 8 && plan[0].list == factory + 0x2bb8e0 / 4);
    photo.time[1] = 60;
    assert(repair_plan(data, &photo, 1, plan) == 1 && plan[0].count == 9);
    data[0x25c2] = 0x80;
    assert(!repair_plan(data, &photo, 1, plan));
    data[0x25c2] = 0x7f;
    photo.time[1] = 125;
    data[0x28e2] = 4;                                // too many: not this kind
    assert(repair_plan(data, &photo, 1, plan) == 1 && plan[0].mode == 4);
    data[0x28e2] = 0;

    // Each listed sample becomes a value between those around it. No other changes.
    for (unsigned y = 0; y < KZ_RAW_H; y++)
        for (unsigned x = 0; x < KZ_RAW_W; x++) mosaic[y][x] = (uint16_t)(1000 * (x % 6 + 6 * (y % 6) % 7) + x / 6);
    static uint16_t good[KZ_RAW_H][KZ_RAW_W];
    memcpy(good, mosaic, sizeof good);
    const unsigned wrong[5][2] = {{104, 200}, {111, 201}, {118, 202}, {3674, 3000}, {3664, 0}};
    for (unsigned i = 0; i < 5; i++) mosaic[wrong[i][1]][wrong[i][0]] = i & 1 ? 0 : 16380;
    mosaic[206][104] = 16380;                       // a bad neighbor that is not in the list
    good[206][104] = 16380;
    unsigned n = repair_plan(data, &photo, 1, plan);
    assert(n == 3);
    for (unsigned i = 0; i < n; i++) repair_samples(mosaic[0], plan + i);
    for (unsigned y = 0; y < KZ_RAW_H; y++)
        for (unsigned x = 0; x < KZ_RAW_W; x++) assert(abs(mosaic[y][x] - good[y][x]) <= (y > 202 && y != 3000 ? 0 : 1));
    assert(mosaic[0][3664] == good[0][3664] && mosaic[202][118] == good[202][118]);
    return 0;
}
