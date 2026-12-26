#ifndef KAIZEN_XE2_SHUTTER_H
#define KAIZEN_XE2_SHUTTER_H
// When the X-E2's two curtains go. Timing outputs of the receiver let them, at a line and a
// clock of a sensor frame. Both go in the same frame up to about 1/100 s. After that the second one
// goes in a later frame. The next frame reads the sensor. Fuji counts in eighths of a line, and the
// factory measured each camera's curtains.
#include <stdbool.h>
#include <stdint.h>

enum { SHUTTER_CLOCKS = 1482 /* a line, at 33 MHz */, SHUTTER_LINES = 556 /* the longest frame */,
       SHUTTER_FRAME = SHUTTER_LINES * 8 };
struct curtains {
    uint32_t first, second;     // clock << 16 | line
    uint32_t lines;             // of these frames
    uint32_t frames;            // from the one where the first goes to the one where the second does
    uint32_t base;              // of an exposure that ends when it is told to: all but its frames
};

static uint32_t shutter_point(uint32_t eighths)
{
    uint32_t clocks = eighths * SHUTTER_CLOCKS / 8 - 2;
    return clocks % SHUTTER_CLOCKS << 16 | clocks / SHUTTER_CLOCKS;
}

// For a time in eighths of a line. 0 is an exposure that goes on until it is told to end: it takes
// `base` and one SHUTTER_FRAME for each of its frames. False if the factory data cannot be right.
static bool shutter_plan(const uint8_t *data, uint32_t time, struct curtains *c)
{
#define FACTORY(at) (data[at] | (int)data[(at) + 1] << 8)
    int lead = data[0x191e] * 8, late = FACTORY(0x1b70) * 4, last = FACTORY(0x1b18) * 8;
    int more = (int16_t)(FACTORY(0x1b3e) - FACTORY(0x1b69));
#undef FACTORY
    if (lead < 8 || lead > 80 || last <= lead || last >= SHUTTER_FRAME || late > 800 || more < -400 || more > 400)
        return false;
    last += more;
    if (last <= lead || last >= SHUTTER_FRAME) return false;
    int end = (int)time - late + lead + more;
    c->first = shutter_point((uint32_t)lead);
    c->second = shutter_point((uint32_t)last);
    c->lines = SHUTTER_LINES;
    c->base = (uint32_t)(last - more + late - lead);
    c->frames = 0;
    if (!time) return true;
    if (end <= last) {
        if (end <= lead) end = lead + 1;
        c->second = shutter_point((uint32_t)end);
        c->lines += (uint32_t)(end / 8 - last / 8);
    } else if (end - last <= lead) {
        c->first = shutter_point(SHUTTER_FRAME - 1);
        c->frames = 1;
    } else {
        uint32_t rest = time - (uint32_t)(last - more + late);
        c->frames = rest / SHUTTER_FRAME + 1;
        c->first = shutter_point(SHUTTER_FRAME * c->frames - rest);
    }
    return true;
}
#endif
