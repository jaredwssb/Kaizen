#include "xe2/shutter.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static uint8_t factory[0x1c00];
static void put(unsigned at, int value)
{
    factory[at] = (uint8_t)value;
    factory[at + 1] = (uint8_t)(value >> 8);
}

// Between the two edges, in clocks.
static uint32_t between(const struct curtains *c)
{
    uint32_t first = (c->first & 0xffff) * SHUTTER_CLOCKS + (c->first >> 16);
    uint32_t second = (c->second & 0xffff) * SHUTTER_CLOCKS + (c->second >> 16);
    return c->frames * SHUTTER_LINES * SHUTTER_CLOCKS + second - first;
}

int test_shutter(void)
{
    // What Fuji's software wrote for the dial's speeds in the emulated X-E2.
    static const struct { uint16_t time; uint8_t frames; uint16_t lines; uint32_t first, second; } fuji[] = {
        { 43, 0, 341, 0x5c80000, 0x2290006 },    { 87, 0, 346, 0x5c80000, 0x50e000b },
        { 174, 0, 357, 0x5c80000, 0x4550016 },   { 348, 0, 379, 0x5c80000, 0x2e3002c },
        { 696, 0, 423, 0x5c80000, 0x5c80057 },   { 984, 0, 459, 0x5c80000, 0x5c8007b },
        { 1392, 0, 510, 0x5c80000, 0x5c800ae },  { 2783, 1, 556, 183u << 16 | 429, 0x5c800dc },
        { 5567, 1, 556, 183u << 16 | 81, 0x5c800dc }, { 11134, 3, 556, 368u << 16 | 497, 0x5c800dc },
        { 22267, 5, 556, 924u << 16 | 217, 0x5c800dc }, { 44534, 10, 556, 0x17000d6, 0x5c800dc },
    };
    struct curtains c;
    assert(!shutter_plan(factory, 1392, &c));
    factory[0x191e] = 1;
    put(0x1b18, 221);
    put(0x1b3e, 0x8000);
    put(0x1b69, 0x8000);
    for (unsigned i = 0; i < sizeof fuji / sizeof *fuji; i++) {
        assert(shutter_plan(factory, fuji[i].time, &c));
        assert(c.first == fuji[i].first && c.second == fuji[i].second && c.lines == fuji[i].lines && c.frames == fuji[i].frames);
    }
    // Every time in between is what was asked for, and the second curtain has time to get across.
    for (uint32_t time = 8; time < 200000; time += time / 97 + 1) {
        assert(shutter_plan(factory, time, &c));
        uint32_t asked = time * SHUTTER_CLOCKS / 8, off = between(&c) - asked + 200;
        assert(off <= 400 + 1482 && c.lines <= SHUTTER_LINES && c.lines - (c.second & 0xffff) >= 335);
        assert((c.first & 0xffff) < c.lines && (!c.frames || c.lines == SHUTTER_LINES));
    }
    // Until told to end: the first goes at once.
    assert(shutter_plan(factory, 0, &c) && c.first == 0x5c80000 && c.second == 0x5c800dc && c.base == 1760);
    // Two photos of a real X-E2S, which closes 2.75 lines early.
    put(0x1b69, 0x8000 + 22);
    assert(shutter_plan(factory, 43, &c) && c.first == 0x5c80000 && c.second == 0x39c0003);
    assert(shutter_plan(factory, 696, &c) && c.first == 0x5c80000 && c.second == 0x1700055);
    for (uint32_t time = 60; time < 200000; time += time / 97 + 1) {
        assert(shutter_plan(factory, time, &c));
        uint32_t off = between(&c) - (time - 22) * SHUTTER_CLOCKS / 8 + 1600;
        assert(off <= 3200 && c.lines <= SHUTTER_LINES);
    }
    put(0x1b18, SHUTTER_LINES - 1);
    put(0x1b69, 0x8000 - 8);
    assert(!shutter_plan(factory, 0, &c)); // correction puts the second curtain outside the frame
    put(0x1b69, 0x100);
    assert(!shutter_plan(factory, 1392, &c));
    puts("PASS  Shutter: Fuji's twelve speeds, all times between, no end, and a real camera's adjustment (host)");
    return 0;
}
