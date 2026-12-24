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

static inline void kz_xtrans_plan(struct kz_sites plan[36][3], int pitch)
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

// Red, green and blue gains in 1/256, as in Fuji's files. Green is amplified too.
enum { KZ_GREEN = 302 };
static const uint16_t kz_daylight[3] = {568, KZ_GREEN, 558};

// To white-balanced 12-bit light, as the looks take it.
static int kz_balance(unsigned sample, unsigned gain)
{
    unsigned v = (sample * gain + 512) / 1024;
    return v > 4095 ? 4095 : (int)v;
}

static inline void kz_xtrans_rgb(const struct kz_sites *sites, const uint16_t *sample,
                          const uint16_t white[3], int rgb[3])
{
    for (unsigned c = 0; c < 3; c++) {
        unsigned sum = 0, n = sites[c].count;
        for (unsigned k = 0; k < n; k++) sum += sample[sites[c].offset[k]];
        // The 36 phases have one through four nearest sites. Constant
        // divisors avoid a runtime divide helper in the freestanding image.
        unsigned mean = n == 1 ? sum : n == 2 ? (sum + 1) / 2 :
                        n == 3 ? (sum + 1) / 3 : (sum + 2) / 4;
        rgb[c] = kz_balance(mean, white[c]);
    }
}

// One 6 x 6 block has 8 red, 20 green and 8 blue samples in any phase, so its
// averages need no interpolation. y counts from the sensor's first row.
static inline void kz_xtrans_cell(const volatile uint16_t *sample, unsigned pitch, unsigned y, unsigned x,
                           const uint16_t white[3], int rgb[3])
{
    unsigned sum[3] = {0, 0, 0};
    for (unsigned j = 0; j < 6; j++, sample += pitch) {
        const uint8_t *row = sensor_cfa[(y + j) % 6];
        for (unsigned i = 0; i < 6; i++) sum[row[(x + i) % 6]] += sample[i];
    }
    for (unsigned c = 0; c < 3; c++)
        rgb[c] = kz_balance(c == 1 ? (sum[1] + 10) / 20 : (sum[c] + 4) / 8, white[c]);
}
#endif
