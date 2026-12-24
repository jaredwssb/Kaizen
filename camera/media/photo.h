#ifndef KZ_PHOTO_JPEG_H
#define KZ_PHOTO_JPEG_H
#include "dng.h"
#include "encode.h"

// The JPEG of a still in memory. `preview` is the one in its DNG, which gives the thumbnail.
// `samples` is room for a few lines. Returns where the picture goes, or null without room.
// That is two bytes after a multiple of 16 from the start, as Fuji's encoder needs it.
enum { KZ_JPEG_SAMPLES = 8 * 160 * 2, KZ_JPEG_EXIF = 65536 + 4 };
uint8_t *kz_photo_exif(uint8_t *file, uint8_t *end, const struct kz_dng *photo, const uint8_t *preview,
                       struct kz_encoder *e, int16_t *samples);
// "2026:12:24 10:30:00". The file has an unknown time before.
void kz_photo_date(uint8_t *file, const char date[19]);
#endif
