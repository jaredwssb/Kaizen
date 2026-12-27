#ifndef KZ_DNG_H
#define KZ_DNG_H
#include <stdbool.h>
#include "../frame.h"
#include <stdint.h>

// An uncompressed X-E2 DNG. The sensor writes its mosaic straight into the
// file's place in memory. The header and a color preview go in front of it, so
// one write stores the photo.
enum {
    KZ_RAW_W = 4992, KZ_RAW_H = 3300, KZ_RAW_TOP = 62, // first sensor row
    KZ_RAW_LEFT = 6, KZ_RAW_RIGHT = 4942, KZ_RAW_BOTTOM = 3296, // Fuji blanks or drops the rest
    KZ_CROP_X = 24, KZ_CROP_Y = 16, KZ_PHOTO_W = 4896, KZ_PHOTO_H = 3264,
    KZ_PREVIEW_W = KZ_PHOTO_W / 6, KZ_PREVIEW_H = KZ_PHOTO_H / 6, // one color cell each
    KZ_DNG_HEADER = 1024, KZ_DNG_RAW = 0x146000,
    KZ_DNG_BYTES = KZ_DNG_RAW + KZ_RAW_W * KZ_RAW_H * 2
};
struct kz_dng {
    uint32_t time[2];           // seconds, as a fraction
    uint16_t iso, boost;        // boost: hundredths of a stop the sensor's gain could not give
    uint16_t white[3];          // red, green and blue gains
    uint8_t look, stops;        // stops: that the sensor got less than the ISO says, for the highlights
    struct kz_glass {           // the lens, if it says what it is
        uint16_t aperture;      // 100 times the F-number, 0 for unknown
        uint16_t focal, shortest, longest, bright[2];   // 0.1 mm, and the widest apertures at both ends
        char name[33];
    } lens;
    uint8_t frame;
};
void kz_dng_header(uint8_t file[KZ_DNG_HEADER], const struct kz_dng *photo);
// "2026:12:24 10:30:00". The header leaves the time unknown.
void kz_dng_date(uint8_t file[KZ_DNG_HEADER], const char date[19]);
// The white balance with the boost, for a picture of the photo.
void kz_dng_gains(const struct kz_dng *photo, uint16_t gains[3]);
// The lens in the Exif directory of a DNG or a JPEG. `tags` has room for KZ_GLASS_TAGS more, and comes back in order.
// The longer values are for `at`. Returns how many tags there are.
enum { KZ_GLASS_TAGS = 6, KZ_GLASS_BYTES = 81 };
struct tag;
unsigned kz_glass_tags(struct tag *tags, unsigned count, const struct kz_glass *lens, uint32_t at, uint32_t make);
void kz_glass_values(uint8_t values[KZ_GLASS_BYTES], const struct kz_glass *lens);
// Only files that kz_dng_header made.
bool kz_dng_read(const uint8_t file[KZ_DNG_HEADER], struct kz_dng *photo);
#endif
