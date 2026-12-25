#include "media/dng.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned at(const uint8_t *p, unsigned bytes)
{
    unsigned value = 0;
    while (bytes--) value = value << 8 | p[bytes];
    return value;
}

// The directories of a TIFF must be in order and point inside the header.
static const uint8_t *tag(const uint8_t *file, unsigned directory, unsigned id)
{
    static const unsigned width[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8};
    const uint8_t *found = NULL, *p = file + directory + 2;
    unsigned last = 0;
    for (unsigned n = at(file + directory, 2); n--; p += 12) {
        assert(at(p, 2) > last && at(p + 2, 2) < sizeof width / sizeof *width);
        last = at(p, 2);
        unsigned bytes = width[at(p + 2, 2)] * at(p + 4, 4);
        assert(bytes <= 4 || at(p + 8, 4) + bytes <= KZ_DNG_HEADER);
        if (last == id) found = p + 8;
    }
    assert(!at(p, 4));
    return found;
}

int test_dng(void)
{
    static uint8_t file[KZ_DNG_HEADER], copy[KZ_DNG_HEADER];
    const struct kz_dng photo = {{2744, 330000}, 800, 70, {579, 302, 567}, 4, 2};
    struct kz_dng read;
    kz_dng_header(file, &photo);
    assert(kz_dng_read(file, &read) && !memcmp(&read, &photo, sizeof read));
    // RAW converters have to add the two stops for the highlights as well. Kaizen lifts them by level.
    const uint8_t *boost = file + at(tag(file, 8, 50730), 4);
    assert(at(boost, 4) == 270 && at(boost + 4, 4) == 100);
    // 0.7 stops are 1.625 times.
    uint16_t gains[3];
    kz_dng_gains(&photo, gains);
    assert(gains[0] >= 939 && gains[0] <= 941 && gains[1] >= 489 && gains[1] <= 491);
    kz_dng_date(file, "2026:12:24 10:30:00");
    assert(kz_dng_read(file, &read) && !memcmp(&read, &photo, sizeof read));

    unsigned raw = at(tag(file, 8, 330), 4), exif = at(tag(file, 8, 34665), 4);
    assert(at(tag(file, raw, 273), 4) + at(tag(file, raw, 279), 4) == KZ_DNG_BYTES);
    assert(at(tag(file, 8, 273), 4) + at(tag(file, 8, 279), 4) <= at(tag(file, raw, 273), 4));
    assert(!strcmp((char *)file + at(tag(file, exif, 36867), 4), "2026:12:24 10:30:00"));
    assert(at(tag(file, exif, 34855), 2) == 800);
    // The crop has to lie in the active area, which starts on a whole color cell.
    const uint8_t *active = file + at(tag(file, raw, 50829), 4), *origin = file + at(tag(file, raw, 50719), 4),
                  *size = file + at(tag(file, raw, 50720), 4);
    assert(!(at(active, 4) % 6) && !(at(active + 4, 4) % 6));
    assert(at(active + 4, 4) + at(origin, 4) + at(size, 4) <= at(active + 12, 4));
    assert(at(active, 4) + at(origin + 4, 4) + at(size + 4, 4) <= at(active + 8, 4));

    // Files from elsewhere are not Kaizen's, even with one byte different.
    static const unsigned places[] = {0, 4, 8, 100, 400, 700, KZ_DNG_HEADER - 1};
    for (unsigned i = 0; i < sizeof places / sizeof *places; i++) {
        memcpy(copy, file, sizeof copy);
        copy[places[i]] ^= 0x40;
        assert(!kz_dng_read(copy, &read));
    }
    puts("PASS  DNG directories, crop and round trip (host)");
    return 0;
}
