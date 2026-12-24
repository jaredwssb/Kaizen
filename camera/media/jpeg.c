#include "jpeg.h"
#include "dng.h"
#include "../xe2/color.h"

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

static uint32_t color(const struct kz_decoder *d, const uint8_t *rgb)
{
    uint32_t pixel = 0xff000000u | (uint32_t)rgb[2] << 16 | (uint32_t)rgb[1] << 8 | rgb[0];
    return d->panel_order ? __builtin_bswap32(pixel) : pixel;
}

static uint8_t level(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

// Only the pixels that the tile shows are converted to RGB.
static void band_ready(void *user, const struct kz_band *b)
{
    struct kz_decoder *d = user;
    const struct kz_image *t = d->tile;
    for (; d->row < t->h && d->y[d->row] < b->y + b->h; d->row++) {
        unsigned y = d->y[d->row] - b->y;
        const uint8_t *luma = b->part[0] + y * b->pitch;
        const uint8_t *blue = b->part[1] + (y >> b->down) * b->chroma_pitch;
        const uint8_t *red = b->part[2] + (y >> b->down) * b->chroma_pitch;
        uint32_t *to = d->screen + (t->y + d->row) * 720 + t->x;
        for (unsigned x = 0; x < t->w; x++) {
            unsigned at = d->x[x] - b->x, c = at >> b->across;
            int l = luma[at], cb = b->gray ? 0 : blue[c] - 128, cr = b->gray ? 0 : red[c] - 128;
            to[x] = color(d, (const uint8_t[3]){ level(l + ((5743 * cr + 2048) >> 12)),
                                                 level(l - ((1410 * cb + 2925 * cr + 2048) >> 12)),
                                                 level(l + ((7258 * cb + 2048) >> 12)) });
        }
    }
}

// After coordinates() has filled the maps. The JPEG is open.
static bool draw_jpeg(struct kz_decoder *d, unsigned scale)
{
    const struct kz_image *t = d->tile;
    d->row = 0;
    return kz_jpeg_draw(&d->jpeg, scale, d->x[0], d->y[0], d->x[t->w - 1] - d->x[0] + 1u,
                        d->y[t->h - 1] - d->y[0] + 1u, band_ready, d);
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
    if (card->files[index].kind != KZ_RAF) return true;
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
    if (!kz_jpeg_open(&d->jpeg, &d->stream) || d->jpeg.width != 160 || d->jpeg.height != 120) return false;
    coordinates(d->x, d->tile->w, 160, false);
    coordinates(d->y, d->tile->h, 106, false);
    for (unsigned i = 0; i < d->tile->h; i++) d->y[i] += 7;
    return draw_jpeg(d, 0);
}

static bool dng_preview(struct kz_decoder *d)
{
    enum { ROW = 3 * KZ_PREVIEW_W };
    const struct kz_image *t = d->tile;
    uint8_t *row = (uint8_t *)d->pool;
    if (t->w > KZ_PREVIEW_W || t->h > KZ_PREVIEW_H) return false;
    coordinates(d->x, t->w, KZ_PREVIEW_W, false);
    coordinates(d->y, t->h, KZ_PREVIEW_H, false);
    for (unsigned y = 0, at = 0; y < t->h; at = d->y[y++] + 1) {
        if (!kz_skip(&d->stream, (d->y[y] - at) * ROW) || kz_read(&d->stream, row, ROW) != ROW) return false;
        uint32_t *to = d->screen + (t->y + y) * 720 + t->x;
        for (unsigned x = 0; x < t->w; x++) to[x] = color(d, row + 3 * d->x[x]);
    }
    return true;
}

// Sample for sample from the middle of the mosaic, with the look it was taken
// with. Five rows are in memory, for the neighbors on each side.
static bool dng_detail(struct kz_decoder *d, const struct kz_dng *photo)
{
    enum { WIDE = 720 + 4, ROW = 2 * WIDE };
    const struct kz_image *t = d->tile;
    uint16_t (*rows)[WIDE] = (uint16_t (*)[WIDE])d->pool;
    _Static_assert(sizeof d->pool >= 5 * ROW, "rows");
    if (t->w > 720 || t->h > KZ_PHOTO_H || photo->look >= sizeof looks / sizeof *looks) return false;
    unsigned top = KZ_CROP_Y + (KZ_PHOTO_H - t->h) / 2, left = KZ_CROP_X + (KZ_PHOTO_W - t->w) / 2;
    uint16_t gains[3];
    kz_dng_gains(photo, gains);
    look_curve(&looks[photo->look], d->curve);
    kz_xtrans_plan(d->sites, WIDE);
    if (!kz_skip(&d->stream, KZ_DNG_RAW - KZ_DNG_HEADER + ((top - 2) * KZ_RAW_W + left - 2) * 2)) return false;
    for (unsigned y = 0; y < t->h; y++) {
        for (unsigned i = 0; y && i < 4 * WIDE; i++) rows[0][i] = rows[1][i];
        for (unsigned i = y ? 4 : 0; i < 5; i++)
            if (((y || i) && !kz_skip(&d->stream, (KZ_RAW_W - WIDE) * 2)) ||
                kz_read(&d->stream, (uint8_t *)rows[i], ROW) != ROW) return false;
        uint32_t *to = d->screen + (t->y + y) * 720 + t->x;
        for (unsigned x = 0; x < t->w; x++) {
            int light[3];
            kz_xtrans_rgb(d->sites[(KZ_RAW_TOP + top + y) % 6 * 6 + (left + x) % 6], rows[2] + 2 + x,
                          gains, light);
            uint32_t pixel = look_pixel(&looks[photo->look], d->curve, light);
            to[x] = color(d, (const uint8_t[3]){ (uint8_t)pixel, (uint8_t)(pixel >> 8), (uint8_t)(pixel >> 16) });
        }
    }
    return true;
}

static bool decode(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
                   uint32_t *screen, void (*preview_ready)(void), kz_draw_whole whole)
{
    d->panel_order = preview_ready != NULL;
    d->screen = screen;
    d->tile = tile;
    if (!tile->w || !tile->h || tile->x + tile->w > 720 || tile->y + tile->h > 480) return false;
    if (tile->index < card->count && card->files[tile->index].kind == KZ_DNG) {
        struct kz_dng photo;
        uint8_t *header = (uint8_t *)d->pool;
        return kz_open(&d->stream, card, tile->index) &&
               kz_read(&d->stream, header, KZ_DNG_HEADER) == KZ_DNG_HEADER && kz_dng_read(header, &photo) &&
               (tile->detail ? dng_detail(d, &photo) : dng_preview(d));
    }
    if (!tile->detail && (preview_ready || (tile->w == 162 && tile->h == 108)) &&
        open_picture(&d->stream, card, tile->index) && thumbnail(d, card)) {
        if (!preview_ready) return true;
        preview_ready();
    }
    if (whole && open_picture(&d->stream, card, tile->index) && whole(d, &d->stream)) return true;
    if (!open_picture(&d->stream, card, tile->index) ||
        !kz_jpeg_open(&d->jpeg, &d->stream)) return false;
    unsigned wide = d->jpeg.width, high = d->jpeg.height, scale = 0;
    if (wide < tile->w || high < tile->h) return false;
    while (!tile->detail && scale < 3 && wide >> (scale + 1) >= tile->w && high >> (scale + 1) >= tile->h) scale++;
    coordinates(d->x, tile->w, wide >> scale, tile->detail);
    coordinates(d->y, tile->h, high >> scale, tile->detail);
    return draw_jpeg(d, scale);
}

bool kz_decode(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
               uint32_t *screen)
{
    return decode(d, card, tile, screen, NULL, NULL);
}

bool kz_panel_photo(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
                    uint32_t *screen, void (*preview_ready)(void), kz_draw_whole whole)
{
    return preview_ready && decode(d, card, tile, screen, preview_ready, whole);
}
