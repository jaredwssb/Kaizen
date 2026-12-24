#include "jpeg.h"
#include "tjpgd/tjpgd.h"

static size_t input(JDEC *jd, uint8_t *dst, size_t n)
{
    struct kz_decoder *d = jd->device;
    return kz_read(&d->stream, dst, (unsigned)n);
}

// Center-sampled source coordinates. Accumulating the remainder keeps
// division and floating point out of the freestanding guest.
static void coordinates(uint16_t *map, unsigned count, unsigned source, bool detail)
{
    unsigned at = detail ? (source - count) / 2 : 0;
    unsigned error = source;
    for (unsigned i = 0; i < count; i++) {
        if (detail) map[i] = (uint16_t)at++;
        else {
            while (error >= 2 * count) {
                error -= 2 * count;
                at++;
            }
            map[i] = (uint16_t)at;
            error += 2 * source;
        }
    }
}

static unsigned lower(const uint16_t *map, unsigned n, unsigned target)
{
    unsigned lo = 0;
    while (lo < n) {
        unsigned mid = (lo + n) / 2;
        if (map[mid] < target) lo = mid + 1;
        else n = mid;
    }
    return lo;
}

static int output(JDEC *jd, void *rgb, JRECT *r)
{
    struct kz_decoder *d = jd->device;
    const struct kz_image *t = d->tile;
    if (r->top > d->y[t->h-1]) return 0; // The last requested row is complete.
    if (r->bottom < d->y[0] ||
        r->right < d->x[0] || r->left > d->x[t->w-1]) return 1;
    unsigned x0 = lower(d->x, t->w, r->left);
    unsigned stride = r->right - r->left + 1;
    for (unsigned y = lower(d->y, t->h, r->top); y < t->h && d->y[y] <= r->bottom; y++) {
        uint32_t *row = d->screen + (t->y + y) * 720 + t->x;
        const uint8_t *line = (uint8_t *)rgb + 3 * stride * (d->y[y] - r->top);
        for (unsigned x = x0; x < t->w && d->x[x] <= r->right; x++) {
            const uint8_t *p = line + 3 * (d->x[x] - r->left);
            uint32_t color = 0xff000000u | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
            row[x] = d->panel_order ? __builtin_bswap32(color) : color;
        }
    }
    return 1;
}

static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// A RAF has an embedded JPEG. Restrict every decoder read to that span.
static bool open_picture(struct kz_stream *s, struct kz_card *card, unsigned index)
{
    if (!kz_open(s, card, index)) return false;
    if (!card->files[index].raf) return true;
    uint8_t h[92];
    if (kz_read(s, h, sizeof h) != sizeof h) return false;
    for (unsigned i = 0; i < 16; i++)
        if (h[i] != (uint8_t)"FUJIFILMCCD-RAW "[i]) return false;
    uint32_t offset = be32(h + 84), length = be32(h + 88);
    if (offset < sizeof h || offset > card->files[index].size || !length ||
        length > card->files[index].size - offset) return false;
    if (kz_read(s, NULL, offset - sizeof h) != offset - sizeof h) return false;
    s->remaining = length;
    return true;
}

// The X-E2 stores a letterboxed JPEG in Exif IFD1. Restrict this fast
// path to the observed orientation and dimensions. On any mismatch the
// caller rewinds and decodes the main JPEG. Reuse the decoder pool for tags.
static bool thumbnail(struct kz_decoder *d, struct kz_card *card)
{
    uint8_t *buf = (uint8_t *)d->pool;
    if (kz_read(&d->stream, buf, 512) != 512 || le32(buf) != 0xe1ffd8ffu ||
        le32(buf + 6) != 0x66697845u || le16(buf + 10) || le32(buf + 12) != 0x002a4949u)
        return false;
    unsigned end = 4 + (buf[4] << 8) + buf[5];
    if (end < 4096 || kz_read(&d->stream, buf + 512, 3584) != 3584) return false;
    const uint8_t *t = buf + 12;
    uint32_t offset = le32(t + 4), start = 0, size = 0;
    bool xe2 = false;
    for (unsigned level = 0; level < 2; level++) {
        if (offset > 4082) return false;
        unsigned n = le16(t + offset);
        if (offset + 6 + n * 12 > 4084) return false;
        const uint8_t *p = t + offset + 2;
        for (unsigned i = 0; i < n; i++, p += 12) {
            unsigned tag = le16(p);
            uint32_t value = le32(p + 8);
            if (!level && tag == 0x110 && le16(p + 2) == 2 && le32(p + 4) == 5 &&
                value <= 4079 && le32(t + value) == 0x32452d58u && !t[value + 4]) xe2 = true;
            if (tag == 0x112 && value != 1) return false;
            if (level && le16(p + 2) == 4 && le32(p + 4) == 1) {
                if (tag == 0x201) start = value;
                if (tag == 0x202) size = value;
            }
        }
        offset = le32(p);
    }
    if (!xe2 || !start || !size || start > end - 12 || size > end - 12 - start) return false;
    if (!open_picture(&d->stream, card, d->tile->index) ||
        kz_read(&d->stream, NULL, start + 12) != start + 12 || size > d->stream.remaining) return false;
    d->stream.remaining = size;
    JDEC jd;
    if (jd_prepare(&jd, input, d->pool, sizeof d->pool, d) != JDR_OK ||
        jd.width != 160 || jd.height != 120) return false;
    coordinates(d->x, d->tile->w, 160, false);
    coordinates(d->y, d->tile->h, 106, false);
    for (unsigned i = 0; i < d->tile->h; i++) d->y[i] += 7;
    JRESULT result = jd_decomp(&jd, output, 0);
    return result == JDR_OK || result == JDR_INTR;
}

static bool decode(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
                   uint32_t *screen, void (*preview_ready)(void))
{
    JDEC jd;
    d->panel_order = preview_ready != NULL;
    d->screen = screen;
    d->tile = tile;
    if (!tile->w || !tile->h || tile->x + tile->w > 720 || tile->y + tile->h > 480) return false;
    if (!tile->detail && (preview_ready || (tile->w == 162 && tile->h == 108)) &&
        open_picture(&d->stream, card, tile->index) && thumbnail(d, card)) {
        if (!preview_ready) return true;
        preview_ready();
    }
    if (!open_picture(&d->stream, card, tile->index) ||
        jd_prepare(&jd, input, d->pool, sizeof d->pool, d) != JDR_OK ||
        jd.width > 8192 || jd.height > 8192 || jd.width < tile->w || jd.height < tile->h)
        return false;
    unsigned scale = 0;
    while (!tile->detail && scale < 3 && (jd.width >> (scale + 1)) >= tile->w &&
           (jd.height >> (scale + 1)) >= tile->h) scale++;
    coordinates(d->x, tile->w, jd.width >> scale, tile->detail);
    coordinates(d->y, tile->h, jd.height >> scale, tile->detail);
    JRESULT result = jd_decomp(&jd, output, (uint8_t)scale);
    return result == JDR_OK || result == JDR_INTR;
}

bool kz_decode(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
               uint32_t *screen)
{
    return decode(d, card, tile, screen, NULL);
}

bool kz_panel_photo(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
                    uint32_t *screen, void (*preview_ready)(void))
{
    return preview_ready && decode(d, card, tile, screen, preview_ready);
}
