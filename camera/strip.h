#ifndef KAIZEN_STRIP_H
#define KAIZEN_STRIP_H

#include "menu.h"
#include <stddef.h>

// Logical overlay geometry. The output format is straight 0xAABBGGRR
// (RGBA bytes on little-endian targets), independent of panel scanout.
enum {
    KZ_STRIP_W = 720, KZ_STRIP_H = 160,
    KZ_TILE_X = 18, KZ_TILE_Y = 70, KZ_TILE_STEP = 99,
    KZ_THUMB_W = 90, KZ_THUMB_H = 72,
};

struct kz_surface {
    uint32_t *pixels;
    size_t capacity; // Number of accessible pixels, including any padding.
    size_t width, height, stride; // In pixels.
};

struct kz_thumbnails {
    uint32_t slot[KZ_RECIPE_COUNT][KZ_THUMB_W * KZ_THUMB_H];
};

struct kz_rect {
    uint16_t x, y, w, h;
};

// One zero-initialized cache per surface. Reset when replacing the pixels or
// thumbnails. On return, dirty[0..count) covers all writes for this update.
struct kz_strip {
    struct kz_rect dirty[1 + KZ_RECIPE_COUNT];
    uint32_t writes; // Includes overdraw.
    uint8_t count, selected, committed, status;
    bool valid, visible;
};

const char *kz_recipe_name(unsigned slot);
bool kz_draw_strip(struct kz_strip *strip, const struct kz_surface *surface,
                   const struct kz_menu *menu, const struct kz_thumbnails *thumbs);

#endif
