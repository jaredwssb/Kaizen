#include "encode.h"
#include "pairs.h"

// Quantizers in natural order, about quality 95 of the usual scale.
#define LUMA(R) \
    R(0,0,2) R(0,1,1) R(0,2,1) R(0,3,2) R(0,4,2) R(0,5,4) R(0,6,5) R(0,7,6) \
    R(1,0,1) R(1,1,1) R(1,2,1) R(1,3,2) R(1,4,3) R(1,5,6) R(1,6,6) R(1,7,6) \
    R(2,0,1) R(2,1,1) R(2,2,2) R(2,3,2) R(2,4,4) R(2,5,6) R(2,6,7) R(2,7,6) \
    R(3,0,1) R(3,1,2) R(3,2,2) R(3,3,3) R(3,4,5) R(3,5,9) R(3,6,8) R(3,7,6) \
    R(4,0,2) R(4,1,2) R(4,2,4) R(4,3,6) R(4,4,7) R(4,5,11) R(4,6,10) R(4,7,8) \
    R(5,0,2) R(5,1,4) R(5,2,6) R(5,3,6) R(5,4,8) R(5,5,10) R(5,6,11) R(5,7,9) \
    R(6,0,5) R(6,1,6) R(6,2,8) R(6,3,9) R(6,4,10) R(6,5,12) R(6,6,12) R(6,7,10) \
    R(7,0,7) R(7,1,9) R(7,2,10) R(7,3,10) R(7,4,11) R(7,5,10) R(7,6,10) R(7,7,10)
#define CHROMA(R) \
    R(0,0,2) R(0,1,2) R(0,2,2) R(0,3,5) R(0,4,10) R(0,5,10) R(0,6,10) R(0,7,10) \
    R(1,0,2) R(1,1,2) R(1,2,3) R(1,3,7) R(1,4,10) R(1,5,10) R(1,6,10) R(1,7,10) \
    R(2,0,2) R(2,1,3) R(2,2,6) R(2,3,10) R(2,4,10) R(2,5,10) R(2,6,10) R(2,7,10) \
    R(3,0,5) R(3,1,7) R(3,2,10) R(3,3,10) R(3,4,10) R(3,5,10) R(3,6,10) R(3,7,10) \
    R(4,0,10) R(4,1,10) R(4,2,10) R(4,3,10) R(4,4,10) R(4,5,10) R(4,6,10) R(4,7,10) \
    R(5,0,10) R(5,1,10) R(5,2,10) R(5,3,10) R(5,4,10) R(5,5,10) R(5,6,10) R(5,7,10) \
    R(6,0,10) R(6,1,10) R(6,2,10) R(6,3,10) R(6,4,10) R(6,5,10) R(6,6,10) R(6,7,10) \
    R(7,0,10) R(7,1,10) R(7,2,10) R(7,3,10) R(7,4,10) R(7,5,10) R(7,6,10) R(7,7,10)
// The transform leaves out these factors for its rows and columns: 1, then the
// square root of 2 times the cosines of 1 to 7 sixteenths of pi.
#define OWN0 1.0
#define OWN1 1.387039845
#define OWN2 1.306562965
#define OWN3 1.175875602
#define OWN4 1.0
#define OWN5 0.785694958
#define OWN6 0.541196100
#define OWN7 0.275899379
#define QUANTIZER(v, u, q) q,
#define STEP(v, u, q) (int32_t)(16777216.0 / (q * OWN##v * OWN##u) + 0.5),  // worked out by the compiler
static const uint8_t quantizers[2][64] = { { LUMA(QUANTIZER) }, { CHROMA(QUANTIZER) } };
static const int32_t steps[2][64] = { { LUMA(STEP) }, { CHROMA(STEP) } };

static const uint8_t scan_order[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

// The example codes from the JPEG standard: how many of each length, then their values.
static const uint8_t dc_counts[2][16] = { { 0, 1, 5, 1, 1, 1, 1, 1, 1 }, { 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1 } };
static const uint8_t ac_counts[2][16] = { { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125 },
                                          { 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119 } };
enum { AC_VALUES = 162, DC_VALUES = 12 };
static const uint8_t ac_values[2][AC_VALUES] = { {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa }, {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
    0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa } };

// Where each coefficient comes in that order.
static const uint8_t places[64] = {
     0,  1,  5,  6, 14, 15, 27, 28,  2,  4,  7, 13, 16, 26, 29, 42,
     3,  8, 12, 17, 25, 30, 41, 43,  9, 11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60,
    21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63 };

static uint8_t *write_pair(uint8_t *to, unsigned v)
{
    to[0] = (uint8_t)(v >> 8);
    to[1] = (uint8_t)v;
    return to + 2;
}

// Writes one table and works out its codes. Values are 0, 1, 2 ... without a list.
static uint8_t *write_codes(uint8_t *to, unsigned id, const uint8_t counts[16], const uint8_t *values,
                            unsigned n, uint32_t *codes)
{
    unsigned code = 0, at = 0;
    *to++ = (uint8_t)id;
    for (unsigned i = 0; i < 16; i++) *to++ = counts[i];
    for (unsigned length = 1; length <= 16; length++, code <<= 1)
        for (unsigned i = 0; i < counts[length - 1]; i++, at++)
            codes[values ? values[at] : at] = code++ << 5 | length;
    for (unsigned i = 0; i < n; i++) *to++ = values ? values[i] : (uint8_t)i;
    return to;
}

void kz_encode_quantizers(uint8_t to[64], unsigned table, unsigned coarse)
{
    for (unsigned k = 0; k < 64; k++) to[k] = (uint8_t)(quantizers[table][scan_order[k]] << coarse);    // at most 12 * 16
}

bool kz_encode_start(struct kz_encoder *e, uint8_t *to, uint8_t *end, unsigned w, unsigned h,
                     unsigned coarse, unsigned restart)
{
    if (end - to < KZ_ENCODE_SLACK || coarse > KZ_ENCODE_COARSEST || (w & 15) || (h & 7)) return false;
    to = write_pair(write_pair(to, 0xffdb), 2 + 2 * 65);
    for (unsigned i = 0; i < 2; i++) {
        *to++ = (uint8_t)i;
        kz_encode_quantizers(to, i, coarse);
        to += 64;
        for (unsigned k = 0; k < 64; k++) e->step[i][k] = steps[i][k] >> coarse;
    }
    to = write_pair(write_pair(to, 0xffc0), 17);
    *to++ = 8;
    to = write_pair(write_pair(to, h), w);
    static const uint8_t parts[10] = { 3, 1, 0x21, 0, 2, 0x11, 1, 3, 0x11, 1 };
    for (unsigned i = 0; i < 10; i++) *to++ = parts[i];
    to = write_pair(write_pair(to, 0xffc4), 2 + 2 * (17 + DC_VALUES) + 2 * (17 + AC_VALUES));
    for (unsigned i = 0; i < 2; i++) {
        to = write_codes(to, i, dc_counts[i], 0, DC_VALUES, e->dc[i]);
        to = write_codes(to, 0x10 | i, ac_counts[i], ac_values[i], AC_VALUES, e->ac[i]);
    }
    if (restart) to = write_pair(write_pair(write_pair(to, 0xffdd), 4), restart);
    to = write_pair(write_pair(to, 0xffda), 12);
    static const uint8_t picture[10] = { 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0 };
    for (unsigned i = 0; i < 10; i++) *to++ = picture[i];
    e->at = to;
    e->end = end;
    e->bits = 0;
    e->room = 32;
    e->before[0] = e->before[1] = e->before[2] = 0;
    e->units = w / 16;
    e->restart = e->count = restart;
    e->number = 0;
    return true;
}

// The fast transform by Arai, Agui and Nakajima for two lines at once. `a` and `b` have
// four words each, `step` words apart: numbers 0 and 1, 2 and 3 ... of the two lines.
static inline __attribute__((always_inline)) void encode_transform(const kz_pair *a, const kz_pair *b, unsigned step,
                                                                    uint32_t *out, unsigned to)
{
    enum { C2 = 25080, C4 = 46341, C6 = 35468, C26 = 85627 };   // in 1/65536
    uint32_t s0 = pair_lows(a[0], b[0]), s1 = pair_highs(a[0], b[0]);
    uint32_t s2 = pair_lows(a[step], b[step]), s3 = pair_highs(a[step], b[step]);
    uint32_t s4 = pair_lows(a[2 * step], b[2 * step]), s5 = pair_highs(a[2 * step], b[2 * step]);
    uint32_t s6 = pair_lows(a[3 * step], b[3 * step]), s7 = pair_highs(a[3 * step], b[3 * step]);
    uint32_t t0 = pair_add(s0, s7), t7 = pair_sub(s0, s7), t1 = pair_add(s1, s6), t6 = pair_sub(s1, s6);
    uint32_t t2 = pair_add(s2, s5), t5 = pair_sub(s2, s5), t3 = pair_add(s3, s4), t4 = pair_sub(s3, s4);
    uint32_t even0 = pair_add(t0, t3), even3 = pair_sub(t0, t3), even1 = pair_add(t1, t2), even2 = pair_sub(t1, t2);
    out[0] = pair_add(even0, even1);
    out[4 * to] = pair_sub(even0, even1);
    uint32_t z1 = pair_scale(pair_add(even2, even3), C4);
    out[2 * to] = pair_add(even3, z1);
    out[6 * to] = pair_sub(even3, z1);
    uint32_t odd0 = pair_add(t4, t5), odd1 = pair_add(t5, t6), odd2 = pair_add(t6, t7);
    uint32_t z5 = pair_scale(pair_sub(odd0, odd2), C2), z2 = pair_add(pair_scale(odd0, C6), z5);
    uint32_t z4 = pair_add(pair_scale(odd2, C26), z5), z3 = pair_scale(odd1, C4);
    uint32_t z11 = pair_add(t7, z3), z13 = pair_sub(t7, z3);
    out[5 * to] = pair_add(z13, z2);
    out[3 * to] = pair_sub(z13, z2);
    out[to] = pair_add(z11, z4);
    out[7 * to] = pair_sub(z11, z4);
}

struct writer { uint8_t *at; uint32_t bits; int room; };

static inline void put_bits(struct writer *w, uint32_t v, int n)       // up to 26, above them zeros
{
    w->room -= n;
    if (w->room >= 0) {
        w->bits |= v << w->room;
        return;
    }
    uint32_t word = w->bits | v >> -w->room;
    w->room += 32;
    w->bits = v << w->room;
    uint8_t *at = w->at;
    if (!((~word - 0x01010101u) & word & 0x80808080u)) {    // no 0xff among them
        at[0] = (uint8_t)(word >> 24);
        at[1] = (uint8_t)(word >> 16);
        at[2] = (uint8_t)(word >> 8);
        at[3] = (uint8_t)word;
        w->at = at + 4;
        return;
    }
    for (int i = 24; i >= 0; i -= 8) {
        *at++ = (uint8_t)(word >> i);
        if ((uint8_t)(word >> i) == 0xff) *at++ = 0;
    }
    w->at = at;
}

static inline int bit_count(int v) { return v ? 32 - __builtin_clz((unsigned)(v < 0 ? -v : v)) : 0; }

static void encode_note(int16_t *values, uint32_t *found, const uint8_t *place, int a, int b)
{
    if (a) {
        values[place[0]] = (int16_t)a;
        found[place[0] >> 5] |= 0x80000000u >> (place[0] & 31);
    }
    if (b) {
        values[place[1]] = (int16_t)b;
        found[place[1] >> 5] |= 0x80000000u >> (place[1] & 31);
    }
}

static void encode_block(struct kz_encoder *e, unsigned part, const int16_t *in, unsigned pitch)
{
    enum { HALF = 2048, WHOLE_BITS = 12 };
    unsigned kind = part != 0;
    const uint32_t *ac = e->ac[kind];
    const int32_t *step = e->step[kind];
    uint32_t half[32], pairs[8], found[2] = { 0, 0 };   // a bit for each place that is not zero, from the top
    int16_t values[64];
    for (unsigned y = 0; y < 4; y++, in += 2 * pitch)
        encode_transform((const kz_pair *)in, (const kz_pair *)(in + pitch), 1, half + y, 4);
    values[0] = 0;
    for (unsigned x = 0; x < 8; x += 2, step += 2) {
        encode_transform(half + 4 * x, half + 4 * x + 4, 1, pairs, 1);
        const uint8_t *place = places + x;
#define QUANTIZE(y) do { \
        int a = pair_low_times(pairs[y], step[8 * (y)]) + HALF, b = pair_high_times(pairs[y], step[8 * (y) + 1]) + HALF; \
        if ((uint32_t)(a | b) >> WHOLE_BITS)                /* most are zero */ \
            encode_note(values, found, place + 8 * (y), a >> WHOLE_BITS, b >> WHOLE_BITS); } while (0)
        QUANTIZE(0); QUANTIZE(1); QUANTIZE(2); QUANTIZE(3);
        QUANTIZE(4); QUANTIZE(5); QUANTIZE(6); QUANTIZE(7);
#undef QUANTIZE
    }
    struct writer w = { e->at, e->bits, e->room };
    int change = values[0] - e->before[part], size = bit_count(change);
    e->before[part] = values[0];
    uint32_t code = e->dc[kind][size];
    put_bits(&w, code >> 5, (int)(code & 31));
    if (size) put_bits(&w, (uint32_t)(change + (change >> 31)) & ((1u << size) - 1), size);
    int last = 0;
    found[0] &= 0x7fffffff;
    for (int i = 0; i < 64; i += 32)
        for (uint32_t left = found[i >> 5]; left;) {
            int zeros = __builtin_clz(left), v = values[i + zeros], run = i + zeros - last - 1;
            left &= ~(0x80000000u >> zeros);
            last = i + zeros;
            for (; run > 15; run -= 16) put_bits(&w, ac[0xf0] >> 5, (int)(ac[0xf0] & 31));
            if (v > 1023) v = 1023;
            if (v < -1023) v = -1023;
            size = bit_count(v);
            code = ac[run << 4 | size];
            put_bits(&w, (code >> 5) << size | ((uint32_t)(v + (v >> 31)) & ((1u << size) - 1)), (int)(code & 31) + size);
        }
    if (last != 63) put_bits(&w, ac[0] >> 5, (int)(ac[0] & 31));
    e->at = w.at;
    e->bits = w.bits;
    e->room = w.room;
}

// Fills the last byte with ones and starts over.
static void encode_flush(struct kz_encoder *e)
{
    struct writer w = { e->at, e->bits, e->room };
    put_bits(&w, 0x7f, 7);
    for (int left = 32 - w.room; left >= 8; left -= 8, w.bits <<= 8) {
        *w.at++ = (uint8_t)(w.bits >> 24);
        if (w.bits >> 24 == 0xff) *w.at++ = 0;
    }
    e->at = w.at;
    e->bits = 0;
    e->room = 32;
    e->before[0] = e->before[1] = e->before[2] = 0;
}

bool kz_encode_row(struct kz_encoder *e, const int16_t *luma, const int16_t *blue, const int16_t *red,
                   unsigned pitch, unsigned chroma_pitch)
{
    for (unsigned i = 0; i < e->units; i++, luma += 16, blue += 8, red += 8) {
        if (e->restart && !e->count) {
            encode_flush(e);
            e->at = write_pair(e->at, 0xffd0 | (e->number++ & 7));
            e->count = e->restart;
        }
        e->count--;
        if (e->end - e->at < KZ_ENCODE_SLACK) return false; // a unit takes 1700 bytes at most
        encode_block(e, 0, luma, pitch);
        encode_block(e, 0, luma + 8, pitch);
        encode_block(e, 1, blue, chroma_pitch);
        encode_block(e, 2, red, chroma_pitch);
    }
    return true;
}

uint8_t *kz_encode_end(struct kz_encoder *e)
{
    encode_flush(e);
    return e->at = write_pair(e->at, 0xffd9);
}
