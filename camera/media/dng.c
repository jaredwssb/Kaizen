#include "dng.h"
#include "tags.h"

enum { DNG_IFD0 = 8, DNG_IFD0_TAGS = 25, DNG_RAW = DNG_IFD0 + 6 + 12 * DNG_IFD0_TAGS, DNG_RAW_TAGS = 19,
       DNG_EXIF_TAGS = 4,       // without a lens
       // Values longer than four bytes, in the order written.
       DNG_BITS = DNG_RAW + 6 + 12 * DNG_RAW_TAGS, DNG_MAKE = DNG_BITS + 6, DNG_MODEL = DNG_MAKE + 10, DNG_SOFTWARE = DNG_MODEL + 6,
       DNG_DATE = DNG_SOFTWARE + 8, DNG_NAME = DNG_DATE + 20, DNG_MATRIX = DNG_NAME + 14, DNG_NEUTRAL = DNG_MATRIX + 72,
       DNG_BOOST = DNG_NEUTRAL + 24, DNG_TIME = DNG_BOOST + 8, DNG_CFA = DNG_TIME + 8, DNG_ACTIVE = DNG_CFA + 36,
       DNG_ORIGIN = DNG_ACTIVE + 16, DNG_SIZE = DNG_ORIGIN + 8, DNG_EXIF = DNG_SIZE + 8,
       DNG_GLASS = DNG_EXIF + 6 + 12 * (DNG_EXIF_TAGS + KZ_GLASS_TAGS), DNG_END = DNG_GLASS + KZ_GLASS_BYTES,
       GLASS_F = 0, GLASS_FOCAL = 8, GLASS_RANGE = 16, GLASS_NAME = 48 };
_Static_assert(DNG_END <= KZ_DNG_HEADER, "header");
_Static_assert(KZ_DNG_HEADER + 3 * KZ_PREVIEW_W * KZ_PREVIEW_H <= KZ_DNG_RAW, "preview");

unsigned kz_glass_tags(struct tag *tags, unsigned count, const struct kz_glass *lens, uint32_t at, uint32_t make)
{
    unsigned letters = 0;
    while (letters < sizeof lens->name - 1 && lens->name[letters]) letters++;
    // A length of more than four bytes, or the name would have to be in the tag itself.
    const struct tag own[KZ_GLASS_TAGS] = {
        {33437, TAG_RATIONAL, 1, at + GLASS_F}, {37386, TAG_RATIONAL, 1, at + GLASS_FOCAL},
        {41989, TAG_SHORT, 1, (lens->focal * 3u + 10) / 20 /* as a lens for 35 mm film */}, {42034, TAG_RATIONAL, 4, at + GLASS_RANGE},
        {42035, TAG_ASCII, 9, make}, {42036, TAG_ASCII, letters < 4 ? 5 : letters + 1, at + GLASS_NAME} };
    if (!lens->aperture) return count;
    for (unsigned i = 0; i < KZ_GLASS_TAGS; i++) {
        unsigned to = count++;
        for (; to && tags[to - 1].id > own[i].id; to--) tags[to] = tags[to - 1];
        tags[to] = own[i];
    }
    return count;
}

void kz_glass_values(uint8_t *values, const struct kz_glass *lens)
{
    const uint16_t pairs[6][2] = { { lens->aperture, 100 }, { lens->focal, 10 }, { lens->shortest, 10 }, { lens->longest, 10 },
                                   { lens->bright[0], 100 }, { lens->bright[1], 100 } };
    if (!lens->aperture) return;
    for (unsigned i = 0; i < 6; i++) {
        tag_long(values + GLASS_F + 8 * i, pairs[i][0]);
        tag_long(values + GLASS_F + 8 * i + 4, pairs[i][1]);
    }
    for (unsigned i = 0; i < sizeof lens->name; i++) values[GLASS_NAME + i] = (uint8_t)lens->name[i];
}

void kz_dng_header(uint8_t *file, const struct kz_dng *photo)
{
    static const struct tag first[] = {
        {254, TAG_LONG, 1, 1}, {256, TAG_LONG, 1, KZ_PREVIEW_W}, {257, TAG_LONG, 1, KZ_PREVIEW_H}, {258, TAG_SHORT, 3, DNG_BITS},
        {259, TAG_SHORT, 1, 1}, {262, TAG_SHORT, 1, 2}, {271, TAG_ASCII, 9, DNG_MAKE}, {272, TAG_ASCII, 5, DNG_MODEL},
        {273, TAG_LONG, 1, KZ_DNG_HEADER}, {274, TAG_SHORT, 1, 1}, {277, TAG_SHORT, 1, 3}, {278, TAG_LONG, 1, KZ_PREVIEW_H},
        {279, TAG_LONG, 1, 3 * KZ_PREVIEW_W * KZ_PREVIEW_H}, {284, TAG_SHORT, 1, 1}, {305, TAG_ASCII, 7, DNG_SOFTWARE},
        {306, TAG_ASCII, 20, DNG_DATE}, {330, TAG_LONG, 1, DNG_RAW}, {34665, TAG_LONG, 1, DNG_EXIF}, {50706, 1, 4, 0x00000401},
        {50707, 1, 4, 0x00000101}, {50708, TAG_ASCII, 14, DNG_NAME}, {50721, TAG_SRATIONAL, 9, DNG_MATRIX},
        {50728, TAG_RATIONAL, 3, DNG_NEUTRAL}, {50730, TAG_SRATIONAL, 1, DNG_BOOST}, {50778, TAG_SHORT, 1, 21 /* D65 */} };
    static const struct tag raw[] = {
        {254, TAG_LONG, 1, 0}, {256, TAG_LONG, 1, KZ_RAW_W}, {257, TAG_LONG, 1, KZ_RAW_H}, {258, TAG_SHORT, 1, 16},
        {259, TAG_SHORT, 1, 1}, {262, TAG_SHORT, 1, 32803}, {273, TAG_LONG, 1, KZ_DNG_RAW}, {277, TAG_SHORT, 1, 1},
        {278, TAG_LONG, 1, KZ_RAW_H}, {279, TAG_LONG, 1, KZ_RAW_W * KZ_RAW_H * 2}, {284, TAG_SHORT, 1, 1},
        {33421, TAG_SHORT, 2, 6 | 6 << 16}, {33422, 1, 36, DNG_CFA}, {50711, TAG_SHORT, 1, 1}, {50714, TAG_SHORT, 1, 0},
        {50717, TAG_SHORT, 1, 16383}, {50719, TAG_LONG, 2, DNG_ORIGIN}, {50720, TAG_LONG, 2, DNG_SIZE},
        {50829, TAG_LONG, 4, DNG_ACTIVE} };
    // The camera's response to daylight, from LibRaw's X-E2 entry. Ten thousandths.
    static const int16_t matrix[9] = { 8458, -2451, -855, -4597, 12447, 2407, -1475, 2482, 6526 };
    // The X-E2's color filters from the first row of the mosaic: rows 2, 3, 4, 5, 0 and 1 of the sensor.
    static const uint8_t cfa[6][7] = { "\0\2\1\2\0\1", "\1\1\0\1\1\2", "\1\1\2\1\1\0", "\2\0\1\0\2\1",
                                       "\1\1\2\1\1\0", "\1\1\0\1\1\2" };
    _Static_assert(sizeof first / sizeof *first == DNG_IFD0_TAGS && sizeof raw / sizeof *raw == DNG_RAW_TAGS, "tags");
    _Static_assert(KZ_RAW_TOP % 6 == 2 && KZ_RAW_LEFT % 6 == 0, "color filters");
    struct tag exif[DNG_EXIF_TAGS + KZ_GLASS_TAGS] = {
        {33434, TAG_RATIONAL, 1, DNG_TIME}, {34855, TAG_SHORT, 1, photo->iso}, {36867, TAG_ASCII, 20, DNG_DATE},
        {65000, TAG_SHORT, 1, photo->look | (uint32_t)photo->stops << 8} };

    for (unsigned i = 0; i < KZ_DNG_HEADER; i++) file[i] = 0;
    file[0] = file[1] = 'I';
    tag_short(file + 2, 42);
    tag_long(file + 4, DNG_IFD0);
    tag_list(file + DNG_IFD0, first, DNG_IFD0_TAGS);
    tag_list(file + DNG_RAW, raw, DNG_RAW_TAGS);
    tag_list(file + DNG_EXIF, exif, kz_glass_tags(exif, DNG_EXIF_TAGS, &photo->lens, DNG_GLASS, DNG_MAKE));
    kz_glass_values(file + DNG_GLASS, &photo->lens);
    for (unsigned i = 0; i < 3; i++) {
        tag_short(file + DNG_BITS + 2 * i, 8);
        tag_long(file + DNG_NEUTRAL + 8 * i, photo->white[1]);
        tag_long(file + DNG_NEUTRAL + 8 * i + 4, photo->white[i]);
    }
    tag_text(file + DNG_MAKE, "FUJIFILM");
    tag_text(file + DNG_MODEL, "X-E2");
    tag_text(file + DNG_SOFTWARE, "Kaizen");
    tag_text(file + DNG_NAME, "Fujifilm X-E2");
    kz_dng_date(file, "    :  :     :  :  ");
    for (unsigned i = 0; i < 9; i++) {
        tag_long(file + DNG_MATRIX + 8 * i, (uint32_t)(int32_t)matrix[i]);
        tag_long(file + DNG_MATRIX + 8 * i + 4, 10000);
    }
    tag_long(file + DNG_BOOST, photo->boost + 100u * photo->stops);
    tag_long(file + DNG_BOOST + 4, 100);
    tag_long(file + DNG_TIME, photo->time[0]);
    tag_long(file + DNG_TIME + 4, photo->time[1]);
    for (unsigned i = 0; i < 36; i++) file[DNG_CFA + i] = cfa[i / 6][i % 6];
    tag_long(file + DNG_ACTIVE + 4, KZ_RAW_LEFT);
    tag_long(file + DNG_ACTIVE + 8, KZ_RAW_BOTTOM);
    tag_long(file + DNG_ACTIVE + 12, KZ_RAW_RIGHT);
    struct kz_frame f = kz_frame(photo->frame);
    tag_long(file + DNG_ORIGIN, KZ_CROP_X - KZ_RAW_LEFT + (KZ_PHOTO_W - f.w) / 2);   // from the active corner
    tag_long(file + DNG_ORIGIN + 4, KZ_CROP_Y + (KZ_PHOTO_H - f.h) / 2);
    tag_long(file + DNG_SIZE, f.w);
    tag_long(file + DNG_SIZE + 4, f.h);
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
    if (tag_get(file) != 0x002a4949u || tag_get(file + 4) != DNG_IFD0) return false;
    // Everything but these fields and the date is the same in each file.
    const uint8_t *exif = file + DNG_EXIF + 2, *glass = file + DNG_GLASS;
    bool lens = tag_get(exif + 12) == (TAG_RATIONAL << 16 | 33437);     // it comes before the ISO
    *photo = (struct kz_dng){ .lens.aperture = 0 };
    for (unsigned i = 1; i < KZ_FRAMES; i++) {
        struct kz_frame f = kz_frame(i);
        if (tag_get(file + DNG_SIZE) == f.w && tag_get(file + DNG_SIZE + 4) == f.h) photo->frame = (uint8_t)i;
    }
    if (lens) {
        photo->lens = (struct kz_glass){ (uint16_t)tag_get(glass + GLASS_F), (uint16_t)tag_get(glass + GLASS_FOCAL),
            (uint16_t)tag_get(glass + GLASS_RANGE), (uint16_t)tag_get(glass + GLASS_RANGE + 8),
            { (uint16_t)tag_get(glass + GLASS_RANGE + 16), (uint16_t)tag_get(glass + GLASS_RANGE + 24) }, "" };
        for (unsigned i = 0; i < sizeof photo->lens.name - 1; i++) photo->lens.name[i] = (char)glass[GLASS_NAME + i];
        exif += 12;
    }
    const uint8_t *own = file + DNG_EXIF + 2 + 12 * (DNG_EXIF_TAGS + (lens ? KZ_GLASS_TAGS : 0) - 1) + 8;
    photo->time[0] = tag_get(file + DNG_TIME);
    photo->time[1] = tag_get(file + DNG_TIME + 4);
    photo->iso = (uint16_t)tag_get(exif + 12 + 8);
    photo->look = own[0];
    photo->stops = own[1];
    photo->boost = (uint16_t)(tag_get(file + DNG_BOOST) - 100u * photo->stops);
    for (unsigned i = 0; i < 3; i++) photo->white[i] = (uint16_t)tag_get(file + DNG_NEUTRAL + 8 * i + 4);
    uint8_t same[KZ_DNG_HEADER];
    kz_dng_header(same, photo);
    kz_dng_date(same, (const char *)file + DNG_DATE);
    for (unsigned i = 0; i < KZ_DNG_HEADER; i++)
        if (file[i] != same[i]) return false;
    return photo->white[0] && photo->white[1] && photo->white[2];
}
