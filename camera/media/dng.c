#include "dng.h"

enum { DNG_ASCII = 2, DNG_SHORT = 3, DNG_LONG = 4, DNG_RATIONAL = 5, DNG_SRATIONAL = 10,
       DNG_IFD0 = 8, DNG_IFD0_TAGS = 25, DNG_RAW = DNG_IFD0 + 6 + 12 * DNG_IFD0_TAGS, DNG_RAW_TAGS = 19,
       DNG_EXIF = DNG_RAW + 6 + 12 * DNG_RAW_TAGS, DNG_EXIF_TAGS = 4,
       // Values longer than four bytes, in the order written.
       DNG_BITS = DNG_EXIF + 6 + 12 * DNG_EXIF_TAGS, DNG_MAKE = DNG_BITS + 6, DNG_MODEL = DNG_MAKE + 10, DNG_SOFTWARE = DNG_MODEL + 6,
       DNG_DATE = DNG_SOFTWARE + 8, DNG_NAME = DNG_DATE + 20, DNG_MATRIX = DNG_NAME + 14, DNG_NEUTRAL = DNG_MATRIX + 72,
       DNG_BOOST = DNG_NEUTRAL + 24, DNG_TIME = DNG_BOOST + 8, DNG_CFA = DNG_TIME + 8, DNG_ACTIVE = DNG_CFA + 36,
       DNG_ORIGIN = DNG_ACTIVE + 16, DNG_SIZE = DNG_ORIGIN + 8, DNG_END = DNG_SIZE + 8 };
_Static_assert(DNG_END <= KZ_DNG_HEADER, "header");
_Static_assert(KZ_DNG_HEADER + 3 * KZ_PREVIEW_W * KZ_PREVIEW_H <= KZ_DNG_RAW, "preview");

static void dng_short(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void dng_long(uint8_t *p, uint32_t v)
{
    dng_short(p, v);
    dng_short(p + 2, v >> 16);
}
static uint32_t dng_get(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void dng_text(uint8_t *p, const char *s)
{
    do *p++ = (uint8_t)*s;
    while (*s++);
}

struct dng_tag { uint16_t id, type; uint32_t count, value; };
static void dng_tags(uint8_t *p, const struct dng_tag *t, unsigned n)
{
    dng_short(p, n);
    for (p += 2; n--; p += 12, t++) {
        dng_short(p, t->id);
        dng_short(p + 2, t->type);
        dng_long(p + 4, t->count);
        dng_long(p + 8, t->value);
    }
}

void kz_dng_header(uint8_t *file, const struct kz_dng *photo)
{
    static const struct dng_tag first[] = {
        {254, DNG_LONG, 1, 1}, {256, DNG_LONG, 1, KZ_PREVIEW_W}, {257, DNG_LONG, 1, KZ_PREVIEW_H}, {258, DNG_SHORT, 3, DNG_BITS},
        {259, DNG_SHORT, 1, 1}, {262, DNG_SHORT, 1, 2}, {271, DNG_ASCII, 9, DNG_MAKE}, {272, DNG_ASCII, 5, DNG_MODEL},
        {273, DNG_LONG, 1, KZ_DNG_HEADER}, {274, DNG_SHORT, 1, 1}, {277, DNG_SHORT, 1, 3}, {278, DNG_LONG, 1, KZ_PREVIEW_H},
        {279, DNG_LONG, 1, 3 * KZ_PREVIEW_W * KZ_PREVIEW_H}, {284, DNG_SHORT, 1, 1}, {305, DNG_ASCII, 7, DNG_SOFTWARE},
        {306, DNG_ASCII, 20, DNG_DATE}, {330, DNG_LONG, 1, DNG_RAW}, {34665, DNG_LONG, 1, DNG_EXIF}, {50706, 1, 4, 0x00000401},
        {50707, 1, 4, 0x00000101}, {50708, DNG_ASCII, 14, DNG_NAME}, {50721, DNG_SRATIONAL, 9, DNG_MATRIX},
        {50728, DNG_RATIONAL, 3, DNG_NEUTRAL}, {50730, DNG_SRATIONAL, 1, DNG_BOOST}, {50778, DNG_SHORT, 1, 21 /* D65 */} };
    static const struct dng_tag raw[] = {
        {254, DNG_LONG, 1, 0}, {256, DNG_LONG, 1, KZ_RAW_W}, {257, DNG_LONG, 1, KZ_RAW_H}, {258, DNG_SHORT, 1, 16},
        {259, DNG_SHORT, 1, 1}, {262, DNG_SHORT, 1, 32803}, {273, DNG_LONG, 1, KZ_DNG_RAW}, {277, DNG_SHORT, 1, 1},
        {278, DNG_LONG, 1, KZ_RAW_H}, {279, DNG_LONG, 1, KZ_RAW_W * KZ_RAW_H * 2}, {284, DNG_SHORT, 1, 1},
        {33421, DNG_SHORT, 2, 6 | 6 << 16}, {33422, 1, 36, DNG_CFA}, {50711, DNG_SHORT, 1, 1}, {50714, DNG_SHORT, 1, 0},
        {50717, DNG_SHORT, 1, 16383}, {50719, DNG_LONG, 2, DNG_ORIGIN}, {50720, DNG_LONG, 2, DNG_SIZE},
        {50829, DNG_LONG, 4, DNG_ACTIVE} };
    // The camera's response to daylight, from LibRaw's X-E2 entry. Ten thousandths.
    static const int16_t matrix[9] = { 8458, -2451, -855, -4597, 12447, 2407, -1475, 2482, 6526 };
    // The X-E2's color filters from the first row of the mosaic: rows 2, 3, 4, 5, 0 and 1 of the sensor.
    static const uint8_t cfa[6][7] = { "\0\2\1\2\0\1", "\1\1\0\1\1\2", "\1\1\2\1\1\0", "\2\0\1\0\2\1",
                                       "\1\1\2\1\1\0", "\1\1\0\1\1\2" };
    _Static_assert(sizeof first / sizeof *first == DNG_IFD0_TAGS && sizeof raw / sizeof *raw == DNG_RAW_TAGS, "tags");
    _Static_assert(KZ_RAW_TOP % 6 == 2 && KZ_RAW_LEFT % 6 == 0, "color filters");
    const struct dng_tag exif[DNG_EXIF_TAGS] = {
        {33434, DNG_RATIONAL, 1, DNG_TIME}, {34855, DNG_SHORT, 1, photo->iso}, {36867, DNG_ASCII, 20, DNG_DATE},
        {65000, DNG_SHORT, 1, photo->look} };

    for (unsigned i = 0; i < KZ_DNG_HEADER; i++) file[i] = 0;
    file[0] = file[1] = 'I';
    dng_short(file + 2, 42);
    dng_long(file + 4, DNG_IFD0);
    dng_tags(file + DNG_IFD0, first, DNG_IFD0_TAGS);
    dng_tags(file + DNG_RAW, raw, DNG_RAW_TAGS);
    dng_tags(file + DNG_EXIF, exif, DNG_EXIF_TAGS);
    for (unsigned i = 0; i < 3; i++) {
        dng_short(file + DNG_BITS + 2 * i, 8);
        dng_long(file + DNG_NEUTRAL + 8 * i, photo->white[1]);
        dng_long(file + DNG_NEUTRAL + 8 * i + 4, photo->white[i]);
    }
    dng_text(file + DNG_MAKE, "FUJIFILM");
    dng_text(file + DNG_MODEL, "X-E2");
    dng_text(file + DNG_SOFTWARE, "Kaizen");
    dng_text(file + DNG_NAME, "Fujifilm X-E2");
    kz_dng_date(file, "    :  :     :  :  ");
    for (unsigned i = 0; i < 9; i++) {
        dng_long(file + DNG_MATRIX + 8 * i, (uint32_t)(int32_t)matrix[i]);
        dng_long(file + DNG_MATRIX + 8 * i + 4, 10000);
    }
    dng_long(file + DNG_BOOST, photo->boost);
    dng_long(file + DNG_BOOST + 4, 100);
    dng_long(file + DNG_TIME, photo->time[0]);
    dng_long(file + DNG_TIME + 4, photo->time[1]);
    for (unsigned i = 0; i < 36; i++) file[DNG_CFA + i] = cfa[i / 6][i % 6];
    dng_long(file + DNG_ACTIVE + 4, KZ_RAW_LEFT);
    dng_long(file + DNG_ACTIVE + 8, KZ_RAW_BOTTOM);
    dng_long(file + DNG_ACTIVE + 12, KZ_RAW_RIGHT);
    dng_long(file + DNG_ORIGIN, KZ_CROP_X - KZ_RAW_LEFT);   // from the active corner
    dng_long(file + DNG_ORIGIN + 4, KZ_CROP_Y);
    dng_long(file + DNG_SIZE, KZ_PHOTO_W);
    dng_long(file + DNG_SIZE + 4, KZ_PHOTO_H);
}

void kz_dng_date(uint8_t *file, const char *date)
{
    for (unsigned i = 0; i < 19; i++) file[DNG_DATE + i] = (uint8_t)date[i];
}

void kz_dng_gains(const struct kz_dng *photo, uint16_t gains[3])
{
    for (unsigned c = 0; c < 3; c++) {
        uint32_t gain = (uint32_t)photo->white[c] << 12;
        for (unsigned i = 0; i < photo->boost && gain < 0x8000u << 12; i++) gain += gain / 144;
        gains[c] = (uint16_t)(gain >> 12);
    }
}

bool kz_dng_read(const uint8_t *file, struct kz_dng *photo)
{
    if (dng_get(file) != 0x002a4949u || dng_get(file + 4) != DNG_IFD0) return false;
    // Everything but these fields and the date is the same in each file.
    const uint8_t *exif = file + DNG_EXIF + 2;
    photo->time[0] = dng_get(file + DNG_TIME);
    photo->time[1] = dng_get(file + DNG_TIME + 4);
    photo->iso = (uint16_t)dng_get(exif + 12 + 8);
    photo->look = (uint16_t)dng_get(exif + 36 + 8);
    photo->boost = (uint16_t)dng_get(file + DNG_BOOST);
    for (unsigned i = 0; i < 3; i++) photo->white[i] = (uint16_t)dng_get(file + DNG_NEUTRAL + 8 * i + 4);
    uint8_t same[KZ_DNG_HEADER];
    kz_dng_header(same, photo);
    kz_dng_date(same, (const char *)file + DNG_DATE);
    for (unsigned i = 0; i < KZ_DNG_HEADER; i++)
        if (file[i] != same[i]) return false;
    return photo->white[0] && photo->white[1] && photo->white[2];
}
