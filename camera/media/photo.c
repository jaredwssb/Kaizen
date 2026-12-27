#include "photo.h"
#include "tags.h"
#include "jpeg.h"
#include "../xe2/color.h"

enum { EXIF_TIFF = 12,          // after both markers, the length and "Exif"
       // From here on counted from there.
       EXIF_IFD0 = 8, EXIF_IFD0_TAGS = 10, EXIF_MORE = EXIF_IFD0 + 6 + 12 * EXIF_IFD0_TAGS, EXIF_MORE_TAGS = 11,
       EXIF_RULES = EXIF_MORE + 6 + 12 * (EXIF_MORE_TAGS + KZ_GLASS_TAGS), EXIF_RULES_TAGS = 2,
       EXIF_IFD1 = EXIF_RULES + 6 + 12 * EXIF_RULES_TAGS, EXIF_IFD1_TAGS = 6,
       EXIF_MAKE = EXIF_IFD1 + 6 + 12 * EXIF_IFD1_TAGS, EXIF_MODEL = EXIF_MAKE + 10, EXIF_SOFTWARE = EXIF_MODEL + 6,
       EXIF_DATE = EXIF_SOFTWARE + 8, EXIF_DENSITY = EXIF_DATE + 20, EXIF_TIME = EXIF_DENSITY + 8,
       EXIF_GLASS = EXIF_TIME + 8, EXIF_THUMB = EXIF_GLASS + KZ_GLASS_BYTES + 1,
       THUMB_W = 160, THUMB_H = 120,      // black above and below, as Fuji's
       EXIF_LEAST = 4096 };     // Review reads this much of the tags at once

static bool thumb_draw(struct kz_encoder *e, const uint8_t *preview, int16_t *luma, unsigned frame)
{
    struct kz_frame f = kz_frame(frame);
    struct kz_image box = kz_fit((struct kz_image){.w = THUMB_W, .h = THUMB_H}, f.w, f.h);
    unsigned w = f.w / 6, h = f.h / 6, dx = divide(w << 10, box.w), dy = divide(h << 10, box.h);
    int16_t *blue = luma + 8 * THUMB_W, *red = blue + 8 * THUMB_W / 2;
    for (unsigned y = 0; y < THUMB_H; y++) {
        int16_t *l = luma + y % 8 * THUMB_W, *b = blue + y % 8 * (THUMB_W / 2), *r = red + y % 8 * (THUMB_W / 2);
        unsigned line = y - (THUMB_H - box.h) / 2;
        unsigned sy = line < box.h ? (KZ_PREVIEW_H - h) / 2 + (line * dy >> 10) : 0;
        if (sy > KZ_PREVIEW_H - 5) sy = KZ_PREVIEW_H - 5;
        const uint8_t *from = preview + sy * KZ_PREVIEW_W * 3;
        int sum[3] = { 0, 0, 0 };
        for (unsigned x = 0; x < THUMB_W; x++) {
            int c[3] = { 0, 0, 0 };
            unsigned col = x - (THUMB_W - box.w) / 2;
            if (line < box.h && col < box.w) {
                unsigned sx = (KZ_PREVIEW_W - w) / 2 + (col * dx >> 10);
                const uint8_t *p = from + sx * 3;
                for (unsigned j = 0; j < 5; j++, p += (KZ_PREVIEW_W - 5) * 3)
                    for (unsigned i = 0; i < 5; i++, p += 3) {
                        c[0] += p[0];
                        c[1] += p[1];
                        c[2] += p[2];
                    }
            }
            l[x] = (int16_t)((306 * c[0] + 601 * c[1] + 117 * c[2]) / 12800 - 256);
            for (unsigned i = 0; i < 3; i++) sum[i] += c[i];
            if (x & 1) {
                b[x / 2] = (int16_t)((-173 * sum[0] - 339 * sum[1] + 512 * sum[2]) / 25600);
                r[x / 2] = (int16_t)((512 * sum[0] - 429 * sum[1] - 83 * sum[2]) / 25600);
                sum[0] = sum[1] = sum[2] = 0;
            }
        }
        if (y % 8 == 7 && !kz_encode_row(e, luma, blue, red, THUMB_W, THUMB_W / 2)) return false;
    }
    return true;
}

uint8_t *kz_photo_exif(uint8_t *file, uint8_t *end, const struct kz_dng *photo, const uint8_t *preview,
                       struct kz_encoder *e, int16_t *samples)
{
    uint8_t *tiff = file + EXIF_TIFF, *thumb = tiff + EXIF_THUMB, *done = 0;
    if (end - file < KZ_JPEG_EXIF) return 0;
    for (unsigned coarse = 0; !done && coarse <= KZ_ENCODE_COARSEST; coarse++) {
        thumb[0] = 0xff;
        thumb[1] = 0xd8;
        if (kz_encode_start(e, thumb + 2, file + 65536, THUMB_W, THUMB_H, coarse, 0) && thumb_draw(e, preview, samples, photo->frame))
            done = kz_encode_end(e);
    }
    if (!done) return 0;
    struct kz_frame f = kz_frame(photo->frame);
    const struct tag first[EXIF_IFD0_TAGS] = {
        {271, TAG_ASCII, 9, EXIF_MAKE}, {272, TAG_ASCII, 5, EXIF_MODEL}, {274, TAG_SHORT, 1, 1},
        {282, TAG_RATIONAL, 1, EXIF_DENSITY}, {283, TAG_RATIONAL, 1, EXIF_DENSITY}, {296, TAG_SHORT, 1, 2},
        {305, TAG_ASCII, 7, EXIF_SOFTWARE}, {306, TAG_ASCII, 20, EXIF_DATE}, {531, TAG_SHORT, 1, 1},
        {34665, TAG_LONG, 1, EXIF_MORE} };
    struct tag more[EXIF_MORE_TAGS + KZ_GLASS_TAGS] = {
        {33434, TAG_RATIONAL, 1, EXIF_TIME}, {34855, TAG_SHORT, 1, photo->iso}, {36864, TAG_BYTES, 4, 0x30333230 /* 0230 */},
        {36867, TAG_ASCII, 20, EXIF_DATE}, {36868, TAG_ASCII, 20, EXIF_DATE}, {37121, TAG_BYTES, 4, 0x00030201},
        {40960, TAG_BYTES, 4, 0x30303130 /* 0100 */}, {40961, TAG_SHORT, 1, 1 /* sRGB */},
        {40962, TAG_LONG, 1, f.w}, {40963, TAG_LONG, 1, f.h}, {40965, TAG_LONG, 1, EXIF_RULES} };
    static const struct tag rules[EXIF_RULES_TAGS] = {
        {1, TAG_ASCII, 4, 0x00383952 /* R98 */}, {2, TAG_BYTES, 4, 0x30303130} };
    const struct tag second[EXIF_IFD1_TAGS] = {
        {259, TAG_SHORT, 1, 6}, {282, TAG_RATIONAL, 1, EXIF_DENSITY}, {283, TAG_RATIONAL, 1, EXIF_DENSITY},
        {296, TAG_SHORT, 1, 2}, {513, TAG_LONG, 1, EXIF_THUMB}, {514, TAG_LONG, 1, (uint32_t)(done - thumb)} };
    while (done < tiff + EXIF_LEAST || (done - file) % 16 != 2) *done++ = 0;
    for (uint8_t *p = file; p < thumb; p++) *p = 0;
    unsigned length = (unsigned)(done - file) - 4;
    static const uint8_t start[10] = { 0xff, 0xd8, 0xff, 0xe1, 0, 0, 'E', 'x', 'i', 'f' };
    for (unsigned i = 0; i < 10; i++) file[i] = start[i];
    file[4] = (uint8_t)(length >> 8);
    file[5] = (uint8_t)length;
    tiff[0] = tiff[1] = 'I';
    tag_short(tiff + 2, 42);
    tag_long(tiff + 4, EXIF_IFD0);
    tag_list(tiff + EXIF_IFD0, first, EXIF_IFD0_TAGS);
    tag_long(tiff + EXIF_IFD0 + 2 + 12 * EXIF_IFD0_TAGS, EXIF_IFD1);
    tag_list(tiff + EXIF_MORE, more, kz_glass_tags(more, EXIF_MORE_TAGS, &photo->lens, EXIF_GLASS, EXIF_MAKE));
    kz_glass_values(tiff + EXIF_GLASS, &photo->lens);
    tag_list(tiff + EXIF_RULES, rules, EXIF_RULES_TAGS);
    tag_list(tiff + EXIF_IFD1, second, EXIF_IFD1_TAGS);
    tag_text(tiff + EXIF_MAKE, "FUJIFILM");
    tag_text(tiff + EXIF_MODEL, "X-E2");
    tag_text(tiff + EXIF_SOFTWARE, "Kaizen");
    kz_photo_date(file, "    :  :     :  :  ");
    tag_long(tiff + EXIF_DENSITY, 72);
    tag_long(tiff + EXIF_DENSITY + 4, 1);
    tag_long(tiff + EXIF_TIME, photo->time[0]);
    tag_long(tiff + EXIF_TIME + 4, photo->time[1]);
    return done;
}

void kz_photo_date(uint8_t *file, const char *date)
{
    for (unsigned i = 0; i < 19; i++) file[EXIF_TIFF + EXIF_DATE + i] = (uint8_t)date[i];
}
