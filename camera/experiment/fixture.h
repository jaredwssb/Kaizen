#ifndef KAIZEN_FIXTURE_H
#define KAIZEN_FIXTURE_H

#include "strip.h"

// A small synthetic scene, prepared once. Both CPUs generate it locally.
// No camera assets, decoding libraries or image files enter the experiment.
static void prepare(struct kz_thumbnails *thumbs)
{
    static const uint32_t skies[] = {
        0xffe2b173, 0xffb8a58d, 0xff85b2ed, 0xffdc8d3a,
        0xffd8c6ed, 0xffbfbfbf, 0xff88b4c6
    };
    for (unsigned i = 0; i < KZ_RECIPE_COUNT; i++)
        for (unsigned y = 0; y < KZ_THUMB_H; y++)
            for (unsigned x = 0; x < KZ_THUMB_W; x++) {
                int dx = (int)x - 44, dy = (int)y - 14;
                uint32_t color = skies[i];
                if (dx * dx + dy * dy < 49)
                    color = 0xfff2ffff;
                unsigned ridge = x < 59 ? 59 - x : x - 59;
                if (y > 22 + ridge / 2)
                    color = 0xff181818 + ((skies[i] & 0x00fefefe) >> 1);
                unsigned peak = x < 22 ? 22 - x : x - 22;
                if (y > 18 + peak * 3 / 4)
                    color = 0xff101010 + ((skies[i] & 0x00fcfcfc) >> 2);
                if (y > 40)
                    color = 0xff241e1a;
                thumbs->slot[i][y * KZ_THUMB_W + x] = color;
            }
}

#endif
