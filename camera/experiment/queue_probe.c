// Offline experiment only. Each group of 32 sensor words uses one width byte
// and a packed stream of residuals against the same X-Trans site six rows up.
// Width 16 escapes to literal words, including any non-image sensor data.
#include <stdint.h>
enum { WIDTH = 4992, HEIGHT = 3300, GROUP = 32, LIMIT = WIDTH * 2 + WIDTH / GROUP };

unsigned encode_row(uint8_t *out, const uint16_t *row, const uint16_t *above)
{
    uint8_t *start = out;
    for (unsigned x = 0; x < WIDTH; x += GROUP) {
        unsigned codes[GROUP], bits = 0;
        for (unsigned i = 0; i < GROUP; i++) {
            int d = row[x + i] - above[x + i];
            codes[i] = d < 0 ? (unsigned)(-2 * d - 1) : (unsigned)(2 * d);
            bits |= codes[i];
        }
        unsigned w = bits ? 32 - __builtin_clz(bits) : 0;
        if (w > 16) w = 16;
        *out++ = (uint8_t)w;
        if (!w) continue;
        unsigned buf = 0, left = 0;
        for (unsigned i = 0; i < GROUP; i++) {
            buf |= (w == 16 ? row[x + i] : codes[i]) << left;
            left += w;
            while (left >= 8) {
                *out++ = (uint8_t)buf;
                buf >>= 8;
                left -= 8;
            }
        }
    }
    return (unsigned)(out - start);
}

#ifndef ARM_PROBE
#include <stdio.h>
#include <string.h>

// Decode only our own freshly encoded row. No card input is parsed here.
static unsigned decode_row(uint16_t *row, const uint8_t *in, const uint16_t *above)
{
    const uint8_t *start = in;
    for (unsigned x = 0; x < WIDTH; x += GROUP) {
        unsigned w = *in++, buf = 0, left = 0;
        for (unsigned i = 0; i < GROUP; i++) {
            while (left < w) {
                buf |= (unsigned)*in++ << left;
                left += 8;
            }
            unsigned code = buf & ((1u << w) - 1);
            buf >>= w;
            left -= w;
            int d = code & 1 ? -(int)(code / 2) - 1 : (int)(code / 2);
            row[x + i] = (uint16_t)(w == 16 ? (int)code : above[x + i] + d);
        }
    }
    return (unsigned)(in - start);
}

int main(void)
{
    static uint16_t history[6][WIDTH], row[WIDTH], decoded[WIDTH];
    static uint8_t packed[LIMIT];
    unsigned bytes = 0, peak = 0, low_bits = 0, above_12 = 0;
    for (unsigned y = 0; y < HEIGHT; y++) {
        uint16_t *above = history[y % 6];
        if (fread(row, sizeof row, 1, stdin) != 1) return 1;
        for (unsigned i = 0; i < WIDTH; i++) {
            peak |= row[i];
            low_bits += (row[i] & 3) != 0;
            above_12 += row[i] > 4095;
        }
        unsigned n = encode_row(packed, row, above);
        if (n > LIMIT || decode_row(decoded, packed, above) != n || memcmp(row, decoded, sizeof row)) return 2;
        memcpy(above, decoded, sizeof row);
        bytes += n;
    }
    if (getchar() != EOF || ferror(stdin)) return 3;
    printf("14-bit eligible %s, predictive %u bytes, %.2f bits/site, %.1f MB/s at 179 ms\n",
           peak < 16384 ? "yes" : "no", bytes, 8.0 * bytes / (WIDTH * HEIGHT), bytes / 179000.0);
    printf("12-bit reduction would change %.1f%% of samples, %.1f%% exceed 4095 before scaling\n",
           100.0 * low_bits / (WIDTH * HEIGHT), 100.0 * above_12 / (WIDTH * HEIGHT));
    return 0;
}
#endif
