#include "baseline.h"

enum { LOOK = 9, WHOLE = 1 << 14 };
static const uint8_t zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

static int byte(struct kz_jpeg *j)
{
    if (j->p == j->end) {
        unsigned n = kz_block(j->in, &j->p);
        if (!n) return -1;
        j->end = j->p + n;
    }
    return *j->p++;
}

static int pair(struct kz_jpeg *j)
{
    int high = byte(j), low = byte(j);
    return high < 0 || low < 0 ? -1 : high << 8 | low;
}

// The next byte of entropy data. A marker ends it, and zeros follow.
static uint32_t entropy(struct kz_jpeg *j)
{
    int c = j->marker ? -1 : byte(j);
    if (c == 0xff) {
        while (c == 0xff) c = byte(j);
        if (!c) return 0xff;
    } else if (c >= 0) return (uint32_t)c;
    if (!j->marker) j->marker = c < 0 ? 0xd9 : (uint8_t)c;
    j->past++;
    return 0;
}

static uint32_t refill(struct kz_jpeg *j)
{
    const uint8_t *p = j->p;
    uint32_t word = 0;
    if (j->end - p >= 4 && !j->marker) {
        word = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        if (!((~word - 0x01010101u) & word & 0x80808080u)) {    // no 0xff among them
            j->p = p + 4;
            return word;
        }
    }
    for (unsigned i = 0; i < 4; i++) word = word << 8 | entropy(j);
    return word;
}

struct bits { uint32_t now, more; int left; };

static inline void use(struct kz_jpeg *j, struct bits *b, unsigned n)      // 1 to 31
{
    b->now = b->now << n | b->more >> (32 - n);
    b->more <<= n;
    b->left -= (int)n;
    if (b->left < 0) {
        unsigned lack = (unsigned)-b->left;
        uint32_t word = refill(j);
        b->now |= word >> (32 - lack);
        b->more = word << lack;
        b->left = 32 - (int)lack;
    }
}

static inline int value(uint32_t top, unsigned size)            // the bits after a code
{
    int v = (int)(top >> (32 - size));
    return top >> 31 ? v : v - (1 << size) + 1;
}

// Entries: value << 16 when complete, WHOLE, run + 1 << 9, size << 5, all bits used.
static bool huffman(struct kz_huffman *h, const uint8_t count[16], bool ac)
{
    unsigned code = 0, at = 0;
    for (unsigned i = 0; i < 512; i++) h->look[i] = 0;
    for (unsigned length = 1; length <= 16; length++, code <<= 1) {
        unsigned n = count[length - 1];
        if (code + n > 1u << length || at + n > 256) return false;
        h->offset[length] = (int)at - (int)code;
        for (unsigned i = 0; i < n; i++, code++, at++) {
            unsigned size = ac ? h->values[at] & 15 : h->values[at], run = ac ? h->values[at] >> 4 : 0;
            if (size > (ac ? 10 : 11)) return false;
            if (length > LOOK) continue;
            uint32_t entry = (run + 1) << 9 | size << 5 | (length + size);
            for (unsigned k = 0; k < 1u << (LOOK - length); k++) {
                unsigned look = code << (LOOK - length) | k;
                h->look[look] = entry;
                if (size && length + size <= LOOK)
                    h->look[look] |= WHOLE | (uint32_t)value((uint32_t)look << (32 - LOOK + length), size) << 16;
            }
        }
        h->most[length] = (int)code - 1;
    }
    return true;
}

// For a code longer than the table. 0 if there is none.
static uint32_t longer(const struct kz_huffman *h, uint32_t now, bool ac)
{
    for (unsigned length = LOOK + 1; length <= 16; length++) {
        int code = (int)(now >> (32 - length));
        if (code <= h->most[length]) {
            unsigned v = h->values[(code + h->offset[length]) & 255], size = ac ? v & 15 : v;
            return ((ac ? v >> 4 : 0) + 1) << 9 | size << 5 | (length + size);
        }
    }
    return 0;
}

static bool tables(struct kz_jpeg *j, int length, bool quant)
{
    while (length > 0) {
        int id = byte(j);
        if (quant) {
            if (id < 0 || id > 3 || length < 65) return false;
            for (unsigned i = 0; i < 64; i++) {
                int q = byte(j);
                if (q <= 0) return false;
                j->table[id][i] = (uint16_t)q;
            }
            length -= 65;
        } else {
            uint8_t count[16];
            int total = 0;
            if (id < 0 || (id & 0xee) || length < 17) return false;
            struct kz_huffman *h = &j->codes[(id >> 4) * 2 + (id & 1)];
            for (unsigned i = 0; i < 16; i++) total += count[i] = (uint8_t)byte(j);
            if (total > 256 || length < 17 + total) return false;
            for (int i = 0; i < total; i++) h->values[i] = (uint8_t)byte(j);
            if (!huffman(h, count, id >> 4)) return false;
            length -= 17 + total;
        }
    }
    return !length;
}

static bool frame(struct kz_jpeg *j, int length, uint8_t ids[3])
{
    int depth = byte(j), high = pair(j), wide = pair(j), parts = byte(j);
    if (depth != 8 || high <= 0 || wide <= 0 || high > KZ_JPEG_SIDE || wide > KZ_JPEG_SIDE ||
        (parts != 1 && parts != 3) || length != 6 + 3 * parts) return false;
    j->width = (uint16_t)wide;
    j->height = (uint16_t)high;
    for (int i = 0; i < parts; i++) {
        int id = byte(j), sampling = byte(j), quant = byte(j);
        if (id < 0 || quant < 0 || quant > 3) return false;
        ids[i] = (uint8_t)id;
        j->quant[i] = (uint8_t)quant;
        if (i ? sampling != 0x11 : sampling != 0x11 && sampling != 0x21 && sampling != 0x12 && sampling != 0x22)
            return false;
        if (!i) {
            j->across = parts == 1 ? 1 : (uint8_t)(sampling >> 4);
            j->down = parts == 1 ? 1 : sampling & 15;
        }
    }
    j->parts = (uint8_t)parts;
    return true;
}

bool kz_jpeg_open(struct kz_jpeg *j, struct kz_stream *in)
{
    uint8_t ids[3];
    j->in = in;
    j->p = j->end = 0;
    j->parts = 0;
    j->restart = 0;
    for (unsigned i = 0; i < 4; i++) {
        j->codes[i].look[0] = 0;
        for (unsigned n = 0; n < 17; n++) j->codes[i].most[n] = -1;
        for (unsigned n = 0; n < 512; n++) j->codes[i].look[n] = 0;
        for (unsigned n = 0; n < 64; n++) j->table[i][n] = 0;
    }
    if (pair(j) != 0xffd8) return false;
    for (;;) {
        int marker = pair(j), length;
        while (marker == 0xffff) marker = 0xff00 | byte(j);
        if (marker < 0xff01 || (length = pair(j)) < 2) return false;
        length -= 2;
        if (marker == 0xffda) {
            if (!j->parts || byte(j) != j->parts || length != 4 + 2 * j->parts) return false;
            for (unsigned i = 0; i < j->parts; i++) {
                int id = byte(j), codes = byte(j);
                if (id != ids[i] || codes < 0 || (codes & 0xee)) return false;
                j->dc[i] = codes >> 4;
                j->ac[i] = 2 + (codes & 15);
                if (!j->table[j->quant[i]][0]) return false;
            }
            return byte(j) == 0 && byte(j) == 63 && byte(j) == 0;
        }
        if (marker == 0xffdb || marker == 0xffc4) {
            if (!tables(j, length, marker == 0xffdb)) return false;
        } else if (marker == 0xffc0) {
            if (j->parts || !frame(j, length, ids)) return false;
        } else if (marker > 0xffc0 && marker < 0xffd0 && marker != 0xffc8 && marker != 0xffcc) {
            return false;                                       // progressive and others
        } else if (marker == 0xffdd) {
            int restart = pair(j);
            if (length != 2 || restart < 0) return false;
            j->restart = (uint16_t)restart;
        } else {
            unsigned here = (unsigned)(j->end - j->p), n = (unsigned)length;
            if (n <= here) j->p += n;
            else {
                j->p = j->end;
                if (!kz_skip(in, n - here)) return false;
            }
        }
    }
}

static uint8_t clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

// The usual fast integer transform with eleven multiplications, in 1/4096.
#define ROTATE(a, b, k, ka, kb, x, y) do { int m_ = ((a) + (b)) * (k); x = m_ + (a) * (ka); y = m_ + (b) * (kb); } while (0)
static inline void transform(const int32_t *in, unsigned step, int out[8], int round)
{
    int a, b, even0 = (in[0] + in[4 * step]) * 4096 + round, even1 = (in[0] - in[4 * step]) * 4096 + round;
    ROTATE(in[2 * step], in[6 * step], 2217, 3135, -7567, a, b);
    int t0 = even0 + a, t3 = even0 - a, t1 = even1 + b, t2 = even1 - b;
    int s7 = in[7 * step], s5 = in[5 * step], s3 = in[3 * step], s1 = in[step];
    int z1 = s7 + s1, z2 = s5 + s3, z3 = s7 + s3, z4 = s5 + s1, z5 = (z3 + z4) * 4816;
    z1 *= -3686; z2 *= -10498; z3 = z3 * -8035 + z5; z4 = z4 * -1598 + z5;
    int o7 = s7 * 1223 + z1 + z3, o5 = s5 * 8410 + z2 + z4, o3 = s3 * 12586 + z2 + z3, o1 = s1 * 6149 + z1 + z4;
    out[0] = t0 + o1; out[7] = t0 - o1; out[1] = t1 + o3; out[6] = t1 - o3;
    out[2] = t2 + o5; out[5] = t2 - o5; out[3] = t3 + o7; out[4] = t3 - o7;
}

static void inverse(int32_t *block, uint8_t *to, unsigned pitch)
{
    int v[8];
    for (int32_t *c = block; c < block + 8; c++) {
        if (!(c[8] | c[16] | c[24] | c[32] | c[40] | c[48] | c[56])) {
            int flat = c[0] * 4;
            for (unsigned i = 0; i < 64; i += 8) c[i] = flat;
            continue;
        }
        transform(c, 8, v, 512);
        for (unsigned i = 0; i < 8; i++) c[8 * i] = v[i] >> 10;
    }
    for (unsigned y = 0; y < 8; y++, to += pitch) {
        transform(block + 8 * y, 1, v, (128 << 17) + (1 << 16));
        for (unsigned i = 0; i < 8; i++) to[i] = clamp(v[i] >> 17);
    }
}

enum use { SKIP, EIGHTH, QUARTER, FULL };

// Decodes one block. A quarter needs no transform: each coefficient adds its own
// average over 4 x 4 pixels to the sum, and only the signs differ between them.
static inline bool block(struct kz_jpeg *j, unsigned part, enum use use_as, uint8_t *to, unsigned pitch)
{
    struct bits b = { j->bits, j->more, j->left };
    const struct kz_huffman *dc = &j->codes[j->dc[part]], *ac = &j->codes[j->ac[part]];
    const uint16_t *quant = j->table[j->quant[part]];
    const int32_t *weight = j->weight[part];
    int32_t *out = j->block, sum[4] = {0, 0, 0, 0};
    uint32_t e = dc->look[b.now >> (32 - LOOK)];
    if (!e && !(e = longer(dc, b.now, false))) return false;
    unsigned size = e >> 5 & 15, all = e & 31;
    if (size) j->before[part] += value(b.now << (all - size), size);
    use(j, &b, all);
    int first = j->before[part];
    // An 8-bit block has norm at most 8 * 128. Rounding to the nearest
    // quantization step adds at most 128. Bound both passes of the integer
    // transform and the quarter-size sums even with damaged entropy data.
    enum { LIMIT = 8 * 128 + 128 };
    if (first < -2048 || first > 2047 || first * quant[0] < -LIMIT || first * quant[0] > LIMIT) return false;
    if (use_as == FULL) {
        for (unsigned i = 0; i < 64; i++) out[i] = 0;
        out[0] = first * quant[0];
    } else if (use_as == QUARTER) sum[0] = first * weight[0];
    for (unsigned k = 1; k < 64; k++) {
        e = ac->look[b.now >> (32 - LOOK)];
        if (!e && !(e = longer(ac, b.now, true))) return false;
        all = e & 31;
        size = e >> 5 & 15;
        int v = (int)e >> 16;
        if (!(e & WHOLE)) {
            if (!size) {
                use(j, &b, all);
                if (e >> 9 != 16) break;                        // the rest is zero
                k += 15;
                continue;
            }
            v = value(b.now << (all - size), size);
        }
        use(j, &b, all);
        k += (e >> 9 & 31) - 1;
        if (k > 63 || v * quant[k] < -LIMIT || v * quant[k] > LIMIT) return false;
        if (use_as == FULL) out[zigzag[k]] = v * quant[k];
        else if (use_as == QUARTER && weight[k]) {
            unsigned at = zigzag[k];
            sum[(at & 1) | (at >> 2 & 2)] += v * weight[k];
        }
    }
    j->bits = b.now;
    j->more = b.more;
    j->left = b.left;
    if (use_as == FULL) inverse(out, to, pitch);
    else if (use_as == EIGHTH) *to = clamp((first * quant[0] + 1028) >> 3);
    else if (use_as == QUARTER) {
        int left = sum[0] + sum[1] + (128 << 14) + (1 << 13), right = left - 2 * sum[1];
        int l = sum[2] + sum[3], r = sum[2] - sum[3];
        to[0] = clamp((left + l) >> 14);
        to[1] = clamp((right + r) >> 14);
        to[pitch] = clamp((left - l) >> 14);
        to[pitch + 1] = clamp((right - r) >> 14);
    }
    return true;
}

static bool skip_block(struct kz_jpeg *j, unsigned part) { return block(j, part, SKIP, 0, 0); }
static bool draw_block(struct kz_jpeg *j, unsigned part, unsigned scale, uint8_t *to, unsigned pitch)
{
    if (scale == 3) return block(j, part, EIGHTH, to, pitch);
    if (scale == 2) return block(j, part, QUARTER, to, pitch);
    if (!scale) return block(j, part, FULL, to, pitch);
    uint8_t whole[64];
    if (!block(j, part, FULL, whole, 8)) return false;
    for (unsigned y = 0; y < 8; y += 2, to += pitch)
        for (unsigned x = 0; x < 8; x += 2) {
            const uint8_t *p = whole + 8 * y + x;
            to[x / 2] = (uint8_t)((p[0] + p[1] + p[8] + p[9] + 2) >> 2);
        }
    return true;
}

// To the next restart mark, whose number is known.
static bool restart(struct kz_jpeg *j, unsigned number, bool scan)
{
    if (!scan) {
        // What was made up after the end must still be among the bits not used.
        if (j->past * 8 > 32u + (unsigned)j->left) return false;
        for (unsigned i = 0; !j->marker && i < 4; i++) entropy(j);
    }
    while (!j->marker) {
        const uint8_t *p = j->p, *end = j->end;
        while (p < end && *p != 0xff) p++;
        j->p = p;
        int c = byte(j);
        if (c < 0) return false;
        if (c == 0xff) {
            while (c == 0xff) c = byte(j);
            if (c < 0) return false;
            j->marker = (uint8_t)c;
        }
    }
    return j->marker == 0xd0 + (number & 7);
}

bool kz_jpeg_draw(struct kz_jpeg *j, unsigned scale, unsigned x, unsigned y, unsigned w, unsigned h,
                  kz_band_ready ready, void *user)
{
    // The average of a cosine over half a block, with the transform's factors. In 1/16384.
    static const int16_t part[8] = { 5793, 5249, 0, -1843, 0, 1232, 0, -1044 };
    unsigned wide = 2u + j->across, high = 2u + j->down, size = 8u >> scale;        // unit: 1 << wide pixels
    unsigned units = (j->width + (1u << wide) - 1) >> wide, rows = (j->height + (1u << high) - 1) >> high;
    if (scale > 3 || !w || !h || x + w > (j->width + (1u << scale) - 1) >> scale ||
        y + h > (j->height + (1u << scale) - 1) >> scale) return false;
    unsigned left = x << scale >> wide, right = (((x + w) << scale) + (1u << wide) - 1) >> wide;
    unsigned top = y << scale >> high, bottom = (((y + h) << scale) + (1u << high) - 1) >> high;
    if (right > units) right = units;
    if (bottom > rows) bottom = rows;
    unsigned pitch = (right - left) * size * j->across, thin = (right - left) * size;
    if (pitch * size * j->down > sizeof j->luma || thin * size > sizeof j->chroma[0]) return false;
    for (unsigned i = 0; i < j->parts; i++)
        for (unsigned k = 0; k < 64; k++) {
            unsigned at = zigzag[k];
            j->weight[i][k] = j->table[j->quant[i]][k] * ((part[at & 7] * part[at >> 3] + (1 << 13)) >> 14);
        }
    struct kz_band band = { { j->luma, j->chroma[0], j->chroma[1] }, left * size * j->across, 0,
                            pitch, size * j->down, pitch, thin,
                            (uint8_t)(j->across - 1), (uint8_t)(j->down - 1), j->parts == 1 };
    unsigned row = 0, column = 0, count = 0, number = 0;    // count: units until the next mark
    for (bool first = true;; first = false) {
        if (!first && !restart(j, number++, count)) return false;
        j->marker = 0;
        j->past = 0;
        j->before[0] = j->before[1] = j->before[2] = 0;
        count = j->restart ? j->restart : units * rows;
        // A stretch between two marks that shows nothing needs no decoding.
        unsigned last = column + count - 1;
        bool skip = last < units && (row < top || last < left || column >= right);
        if (!skip) {
            j->bits = refill(j);
            j->more = refill(j);
            j->left = 32;
        }
        while (count) {
            bool wanted = row >= top && column >= left && column < right;
            for (unsigned i = 0; !skip && i < j->parts; i++) {
                unsigned across = i ? 1 : j->across, down = i ? 1 : j->down, line = i ? thin : pitch;
                uint8_t *to = i ? j->chroma[i - 1] : j->luma;
                if (wanted) to += (column - left) * size * across;
                for (unsigned v = 0; v < down; v++)
                    for (unsigned u = 0; u < across; u++)
                        if (!(wanted ? draw_block(j, i, scale, to + v * size * line + u * size, line) :
                                       skip_block(j, i))) return false;
            }
            column++;
            if (row >= top && column == right) {
                if (!skip && j->past * 8 > 32u + (unsigned)j->left) return false;
                band.y = row * size * j->down;
                ready(user, &band);
                if (row + 1 == bottom) return true;
            }
            if (column == units) {
                column = 0;
                row++;
            }
            if (skip && count == 1) break;                  // tells restart() to look for the mark
            count--;
        }
    }
}
