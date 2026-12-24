#ifndef KAIZEN_XE2_XTRANS_H
#define KAIZEN_XE2_XTRANS_H
#include <stdint.h>

// X-E2 catalog sensor_cfa at sensor origin, before the 62-row optical margin.
// Samples are 14 bits in 16-bit containers, black 0, full scale 16380.
static const uint8_t sensor_cfa[6][6] = {
    {1,1,2,1,1,0}, {1,1,0,1,1,2}, {0,2,1,2,0,1},
    {1,1,0,1,1,2}, {1,1,2,1,1,0}, {2,0,1,0,2,1}
};

// Average equidistant nearest sites for each missing channel. A two-site
// border around the requested crop keeps the kernel inside the DMA buffer.
struct kz_sites {
    int16_t offset[8];
    uint8_t count;
};

static void kz_xtrans_plan(struct kz_sites plan[36][3], int pitch)
{
    for (int y = 0; y < 6; y++) for (int x = 0; x < 6; x++) {
        int nearest[3] = {9, 9, 9};
        for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) {
            unsigned channel = sensor_cfa[(y + j + 6) % 6][(x + i + 6) % 6];
            struct kz_sites *s = &plan[y * 6 + x][channel];
            int d = i * i + j * j;
            if (d < nearest[channel]) {
                nearest[channel] = d;
                s->count = 0;
            }
            if (d == nearest[channel]) s->offset[s->count++] = (int16_t)(j * pitch + i);
        }
    }
}

static void kz_xtrans_rgb(const struct kz_sites *sites, const uint16_t *sample, int rgb[3])
{
    static const unsigned white[] = {568, 302, 558};
    for (unsigned c = 0; c < 3; c++) {
        unsigned sum = 0, n = sites[c].count;
        for (unsigned k = 0; k < n; k++) sum += sample[sites[c].offset[k]];
        // The 36 phases have one through four nearest sites. Constant
        // divisors avoid a runtime divide helper in the freestanding image.
        unsigned mean = n == 1 ? sum : n == 2 ? (sum + 1) / 2 :
                        n == 3 ? (sum + 1) / 3 : (sum + 2) / 4;
        unsigned v = (mean * white[c] + 604) / 1208;
        rgb[c] = v > 4095 ? 4095 : (int)v;
    }
}
#endif
