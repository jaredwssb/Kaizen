#ifndef KZ_ENCODE_H
#define KZ_ENCODE_H
#include <stdbool.h>
#include <stdint.h>

// Baseline JPEG in memory: YCbCr with 16 x 8 pixels per unit, as Fuji's files.
struct kz_encoder {
    uint8_t *at, *end;
    uint32_t bits;              // the next ones to write, from the top
    int room;                   // how many of the 32 are empty
    int before[3];
    unsigned units, restart, count, number;
    int32_t step[2][64];        // 2^24 over the quantizer and the transform's own factors
    uint32_t dc[2][12], ac[2][256];     // code << 5 | length
};
enum { KZ_ENCODE_COARSEST = 4, KZ_ENCODE_SLACK = 8192 };

// The quantizers in the order of the file, for brightness (0) or color (1).
void kz_encode_quantizers(uint8_t to[64], unsigned table, unsigned coarse);
// The headers from the quantizers to the start of the picture. Each step of `coarse`
// doubles the quantizers. `restart` is in units, 0 for none.
bool kz_encode_start(struct kz_encoder *e, uint8_t *to, uint8_t *end, unsigned w, unsigned h,
                     unsigned coarse, unsigned restart);
// One row of units: eight lines of samples around 0, twice their value, from a multiple
// of four bytes on. The pitches are even.
// False when the file could get too long.
bool kz_encode_row(struct kz_encoder *e, const int16_t *luma, const int16_t *blue, const int16_t *red,
                   unsigned pitch, unsigned chroma_pitch);
// Returns the end of the file.
uint8_t *kz_encode_end(struct kz_encoder *e);
#endif
