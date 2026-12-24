#ifndef KZ_BASELINE_H
#define KZ_BASELINE_H
#include "card.h"

// Baseline JPEG for the panel: a reduced picture, or a part of it at full size.
// Gray or YCbCr with 8 x 8, 16 x 8, 8 x 16 or 16 x 16 pixels per unit. The longest panorama has 9600.
enum { KZ_JPEG_SIDE = 16384 };
struct kz_huffman {
    uint32_t look[512];             // by the next nine bits, 0 if the code is longer
    int32_t most[17], offset[17];   // highest code of each length and where its values are
    uint8_t values[256];
};
struct kz_jpeg {
    struct kz_stream *in;
    const uint8_t *p, *end;
    uint32_t bits, more;            // the next 32 bits, then `left` more
    int left;
    unsigned past;                  // bytes made up after the data ended
    uint8_t marker;
    uint16_t width, height, restart;
    uint8_t parts, across, down;    // components, and luma blocks per unit
    uint8_t quant[3], dc[3], ac[3];
    int before[3];
    uint16_t table[4][64];          // in the file's zigzag order
    int32_t weight[3][64];
    struct kz_huffman codes[4];     // DC 0 and 1, AC 0 and 1
    int32_t block[64];
    uint8_t luma[32768], chroma[2][16384];
};

// One row of units. The first sample is at (x, y) of the reduced picture.
struct kz_band {
    const uint8_t *part[3];
    unsigned x, y, w, h, pitch, chroma_pitch;
    uint8_t across, down;           // shifts from a pixel to its chroma
    bool gray;
};
typedef void (*kz_band_ready)(void *user, const struct kz_band *band);

bool kz_jpeg_open(struct kz_jpeg *j, struct kz_stream *in);
// Reduces by 1 << scale, up to 3. Delivers at least the given part, top to bottom.
bool kz_jpeg_draw(struct kz_jpeg *j, unsigned scale, unsigned x, unsigned y, unsigned w, unsigned h,
                  kz_band_ready ready, void *user);
#endif
