#ifndef KAIZEN_STRIP_H
#define KAIZEN_STRIP_H

#include "menu.h"
#include <stddef.h>

// Everything Kaizen puts over the picture is in this strip at the bottom: one
// line of values while shooting, the rows of the Q menu while that is open.
// The output format is straight 0xAABBGGRR (RGBA bytes on little-endian
// targets), independent of panel scanout.
enum {
    KZ_STRIP_W = 720, KZ_STRIP_H = 160, KZ_MARGIN = 24,
    KZ_CELL_X = 144, KZ_CELL_Y = 64, KZ_CELL_W = 72, KZ_CELL_STEP = 80, // The seven columns of a row.
    KZ_THUMB_W = KZ_CELL_W, KZ_THUMB_H = 48,
};

struct kz_surface {
    uint32_t *pixels;
    size_t capacity; // Number of accessible pixels, including any padding.
    size_t width, height, stride; // In pixels.
};

struct kz_thumbnails {
    uint32_t slot[KZ_RECIPE_COUNT][KZ_THUMB_W * KZ_THUMB_H];
};

// What the camera's own dials say. Zero-initialize for not known and zero.
enum { KZ_SPEED_UNKNOWN, KZ_SPEED_B, KZ_SPEED_T, KZ_SPEED_4, KZ_SPEED_8, KZ_SPEED_15, KZ_SPEED_30,
       KZ_SPEED_60, KZ_SPEED_125, KZ_SPEED_180, KZ_SPEED_250, KZ_SPEED_500, KZ_SPEED_1000,
       KZ_SPEED_2000, KZ_SPEED_4000, KZ_SPEED_A, KZ_SPEED_COUNT };
struct kz_dials {
    uint8_t speed;
    int8_t compensation; // Thirds of a stop, -9 to 9.
    uint16_t aperture; // 100 times the F-number.
};

struct kz_rect {
    uint16_t x, y, w, h;
};

// One zero-initialized cache per surface. Reset when replacing the pixels or
// thumbnails. On return, dirty[0..count) covers all writes for this update.
enum { KZ_DIRTY_MOST = 5 };
enum kz_notice { KZ_NO_NOTICE, KZ_NOT_TAKEN, KZ_NOT_SAVED, KZ_RAW_NOT_SAVED, KZ_BATTERY_LOW, KZ_NOT_ERASED, KZ_NOT_IN_FOCUS, KZ_IN_FOCUS, KZ_NOTICE_COUNT };
enum { KZ_ERASING = 255 };
struct kz_strip {
    uint8_t notice; // Set by the caller. Shown above the shooting line.
    uint8_t saving; // Also set by the caller: how many photos are not on the card yet, or KZ_ERASING.
    uint16_t seconds; // And this: how long the shutter has been open. Takes the place of the speed.
    struct kz_rect dirty[KZ_DIRTY_MOST];
    uint32_t writes; // Includes overdraw.
    uint8_t selected[KZ_ROWS], committed[KZ_ROWS];
    struct kz_dials dials;
    uint16_t counted;
    uint8_t count, row, status, noticed, waited;
    bool valid, open;
};

const char *kz_choice_name(unsigned row, unsigned choice); // NULL past the end.
bool kz_draw_strip(struct kz_strip *strip, const struct kz_surface *surface, const struct kz_menu *menu,
                   const struct kz_dials *dials, const struct kz_thumbnails *thumbs);

#endif
