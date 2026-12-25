#include "views.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t pixels[720 * 480 + 2];

int test_views(void)
{
    struct kz_views v = {0};
    struct kz_menu m = {0};
    struct kz_image image;
    struct kz_surface out = {pixels + 1, 720 * 480, 720, 480, 720};
    pixels[0] = pixels[720 * 480 + 1] = 123;
#define PRESS(k) assert(kz_navigate(&v, &m, KZ_##k, 14))
    assert(kz_navigate(&v, &m, KZ_PLAY, 0));
    assert(!kz_image_at(&v, 0, &image) && kz_draw_view(&v, &out));
    PRESS(MENU_OK);
    PRESS(DISP_BACK);
    assert(v.view == KZ_LIVE);
    PRESS(PLAY);
    assert(kz_image_at(&v, 0, &image) && image.w == 720 && !image.detail);
    PRESS(DIAL_PRESS);
    assert(kz_image_at(&v, 0, &image) && image.detail);
    PRESS(DIAL_RIGHT);
    PRESS(DISP_BACK);
    PRESS(DISP_BACK);
    assert(v.view == KZ_GRID && v.index == 1);
    for (unsigned i = 0; i < 12; i++) {
        assert(kz_image_at(&v, i, &image) && image.index == i);
        assert(image.x + image.w <= 696 && image.y + image.h <= 456);
    }
    assert(!kz_image_at(&v, 12, &image));
    PRESS(UP);
    for (int i = 0; i < 4; i++) PRESS(DOWN);
    PRESS(DIAL_RIGHT);
    assert(v.index == 13 && kz_image_at(&v, 1, &image) && image.index == 13);
    assert(!kz_image_at(&v, 2, &image));
    assert(kz_draw_view(&v, &out));
    assert(out.pixels[135 * 720 + 194] == 0xffffffffu);
    PRESS(UP);
    assert(v.index == 9);
    PRESS(MENU_OK);
    assert(v.view == KZ_PHOTO);
    PRESS(PLAY);
    PRESS(MENU_OK);
    PRESS(DIAL_RIGHT);
    PRESS(DOWN);
    PRESS(DIAL_RIGHT);
    assert(kz_draw_view(&v, &out));
    PRESS(DISP_BACK);
    assert(!v.kept.files && !v.trial.brightness);
    PRESS(MENU_OK);
    PRESS(DIAL_RIGHT);
    PRESS(DOWN);
    PRESS(DIAL_RIGHT);
    PRESS(DIAL_PRESS);
    assert(v.view == KZ_LIVE && v.kept.files == 1 && v.kept.brightness == 1);
    // Brightness stops at both ends, and only OK keeps it.
    PRESS(MENU_OK);
    PRESS(DOWN);
    assert(v.line == KZ_SET_BRIGHTNESS);
    for (int i = 0; i < 6; i++) {
        assert(kz_draw_view(&v, &out));
        PRESS(DIAL_LEFT);
    }
    assert(v.trial.brightness == -2 && v.kept.brightness == 1);
    PRESS(DISP_BACK);
    assert(v.view == KZ_LIVE && v.kept.brightness == 1);
    PRESS(MENU_OK);
    assert(v.trial.brightness == 1);
    PRESS(DOWN);
    PRESS(DOWN);
    PRESS(MENU_OK);
    assert(v.view == KZ_SETUP);
    PRESS(DOWN);
    PRESS(MENU_OK);
    assert(v.view == KZ_SETUP);
    PRESS(DOWN);
    PRESS(DOWN);
    PRESS(MENU_OK);
    assert(v.view == KZ_INFO && kz_draw_view(&v, &out));
    static uint32_t plain[720 * 480];
    memcpy(plain, out.pixels, sizeof plain);
    v.reports = true;
    memset(v.report, 0xff, sizeof v.report);        /* the longest line stays on the screen */
    assert(kz_draw_view(&v, &out) && memcmp(plain, out.pixels, sizeof plain));
    for (int y = 0; y < KZ_DISPLAY_H; y++) assert(!out.pixels[y * 720 + 719]);
    v.reports = false;
    PRESS(DISP_BACK);
    assert(v.line == KZ_SET_ABOUT && v.view == KZ_SETUP);
    for (int i = KZ_PHOTO; i <= KZ_INFO; i++) {
        v.view = (enum kz_view)i;
        v.trial.files = 2;
        assert(!kz_navigate(&v, &m, KZ_SHUTTER_HALF, 0));
        assert(v.view == KZ_LIVE && v.trial.files == 1);
        v.view = (enum kz_view)i;
        assert(!kz_navigate(&v, &m, KZ_SHUTTER_FULL, 0) && v.view == KZ_LIVE);
    }
    // To erase the card takes a turn on its line and then OK. Everything else leaves it alone.
#define TO_FORMAT() (v.view == KZ_LIVE ? (void)0 : (void)kz_navigate(&v, &m, KZ_SHUTTER_HALF, 0)); PRESS(MENU_OK); PRESS(DOWN); PRESS(DOWN)
    TO_FORMAT();
    PRESS(DIAL_RIGHT);
    assert(v.line == KZ_SET_FORMAT && !v.erase);        // this Kaizen cannot
    v.erases = true;
    PRESS(MENU_OK);
    assert(v.view == KZ_LIVE && !v.erase_now);
    TO_FORMAT();
    PRESS(DIAL_RIGHT);
    assert(v.erase && kz_draw_view(&v, &out));
    PRESS(DIAL_LEFT);
    PRESS(MENU_OK);
    assert(!v.erase_now);
    TO_FORMAT();
    PRESS(DIAL_RIGHT);
    PRESS(UP);
    PRESS(MENU_OK);
    assert(v.view == KZ_LIVE && !v.erase && !v.erase_now);
    TO_FORMAT();
    PRESS(DIAL_RIGHT);
    PRESS(DISP_BACK);
    assert(v.view == KZ_LIVE && !v.erase && !v.erase_now);
    TO_FORMAT();
    PRESS(DIAL_RIGHT);
    assert(!kz_navigate(&v, &m, KZ_SHUTTER_HALF, 0) && !v.erase && !v.erase_now);
    TO_FORMAT();
    PRESS(DIAL_RIGHT);
    PRESS(DIAL_PRESS);
    assert(v.view == KZ_LIVE && !v.erase && v.erase_now);
    v.erase_now = false;
    assert(kz_menu_press(&m, KZ_QUICK_MENU));
    assert(!kz_navigate(&v, &m, KZ_MENU_OK, 0) && v.view == KZ_LIVE);
    v.view = KZ_GRID;
    v.count = UINT16_MAX;
    v.index = UINT16_MAX - 1;
    assert(kz_draw_view(&v, &out));
    out.capacity--;
    assert(!kz_draw_view(&v, &out));
    assert(pixels[0] == 123 && pixels[720 * 480 + 1] == 123);
    puts("PASS  Review, Setup and shutter priority (host)");
    return 0;
}
