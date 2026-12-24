#ifndef KAIZEN_VIEWS_H
#define KAIZEN_VIEWS_H

#include "strip.h"

enum kz_view { KZ_LIVE, KZ_PHOTO, KZ_GRID, KZ_DETAIL, KZ_SETUP, KZ_INFO };
enum { KZ_COLUMNS = 4, KZ_PAGE = 12, KZ_DISPLAY_H = 480 };
struct kz_preferences {
    uint8_t files; // JPEG, RAW, both.
    int8_t brightness; // -2 to +2.
    uint8_t auto_iso; // How far Auto goes: from 0 for 400 to 4 for 6400.
};
enum kz_setup { KZ_SET_FILES, KZ_SET_BRIGHTNESS, KZ_SET_AUTO_ISO, KZ_SET_FORMAT, KZ_SET_CONNECT, KZ_SET_ABOUT, KZ_SET_LINES };
static inline bool kz_same_preferences(struct kz_preferences a, struct kz_preferences b)
{
    return a.files == b.files && a.brightness == b.brightness && a.auto_iso == b.auto_iso;
}
struct kz_views {
    enum kz_view view;
    enum { KZ_NO_ERROR, KZ_CARD_FAILED, KZ_PHOTO_FAILED, KZ_SAVE_FAILED } error;
    uint16_t index, count; // Newest first. Stable for one Review session.
    uint8_t line; // Of Setup, enum kz_setup.
    struct kz_preferences kept, trial;
};

// Call before the Q menu. False passes the control through, including both shutter stages.
bool kz_navigate(struct kz_views *v, const struct kz_menu *menu, enum kz_control key, uint16_t count);
// Request decoded images by index. A detail request is a centered 1:1 crop.
// The provider fills these rectangles before painting the overlay, outside the input path.
struct kz_image {
    uint16_t index, x, y, w, h, detail;
};
static inline struct kz_image kz_tile(unsigned index, unsigned slot)
{
    return (struct kz_image){index, 24 + 170 * (slot % 4), 24 + 122 * (slot / 4), 162, 108, 0};
}
bool kz_image_at(const struct kz_views *v, unsigned slot, struct kz_image *image);
bool kz_draw_view(const struct kz_views *v, const struct kz_surface *out);
#endif
