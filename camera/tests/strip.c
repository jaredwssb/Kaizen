#include "strip.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { STRIDE = KZ_STRIP_W + 9, GUARD = 17, N = STRIDE * KZ_STRIP_H };
static uint32_t buffer[GUARD + N + GUARD], reference[KZ_STRIP_W * KZ_STRIP_H];
static struct kz_thumbnails thumbs;
static struct kz_strip strip;
static const struct kz_surface surface = {
    buffer + GUARD, N, KZ_STRIP_W, KZ_STRIP_H, STRIDE
};

static void check_frame(const struct kz_menu *m)
{
    struct kz_strip fresh = {0};
    struct kz_surface expected = {
        reference, KZ_STRIP_W * KZ_STRIP_H, KZ_STRIP_W, KZ_STRIP_H, KZ_STRIP_W
    };
    assert(kz_draw_strip(&fresh, &expected, m, &thumbs));
    assert(kz_draw_strip(&strip, &surface, m, &thumbs));
    assert(strip.count <= 1 + KZ_RECIPE_COUNT);
    // Reconstruct what a display would see if it copied only reported rectangles.
    static uint32_t display[KZ_STRIP_W * KZ_STRIP_H];
    for (int i = 0; i < strip.count; i++) {
        struct kz_rect r = strip.dirty[i];
        assert(r.w && r.h && r.x + r.w <= KZ_STRIP_W && r.y + r.h <= KZ_STRIP_H);
        for (int y = r.y; y < r.y + r.h; y++)
            memcpy(display + y * KZ_STRIP_W + r.x, surface.pixels + y * STRIDE + r.x,
                   r.w * sizeof(uint32_t));
    }
    assert(memcmp(display, reference, sizeof display) == 0);
    for (int y = 0; y < KZ_STRIP_H; y++) {
        const uint32_t *row = surface.pixels + y * STRIDE;
        assert(memcmp(row, reference + y * KZ_STRIP_W, KZ_STRIP_W * sizeof(uint32_t)) == 0);
        for (int x = KZ_STRIP_W; x < STRIDE; x++)
            assert(row[x] == 0xa5a5a5a5u);
    }
    for (int i = 0; i < GUARD; i++)
        assert(buffer[i] == 0xa5a5a5a5u && buffer[GUARD + N + i] == 0xa5a5a5a5u);
}

static void bad_surfaces(void)
{
    struct kz_menu m = {.mode = KZ_BROWSING};
    struct kz_surface bad = surface;
    bad.capacity = (KZ_STRIP_H - 1) * STRIDE + KZ_STRIP_W - 1;
    assert(!kz_draw_strip(&strip, &bad, &m, &thumbs));
    bad = surface;
    bad.stride = KZ_STRIP_W - 1;
    assert(!kz_draw_strip(&strip, &bad, &m, &thumbs));
    bad.stride = SIZE_MAX;
    assert(!kz_draw_strip(&strip, &bad, &m, &thumbs));
    bad = surface;
    bad.height--;
    assert(!kz_draw_strip(&strip, &bad, &m, &thumbs));
    m.selected = KZ_RECIPE_COUNT;
    assert(!kz_draw_strip(&strip, &surface, &m, &thumbs));
    assert(!strip.valid);
}

int test_strip(void)
{
    memset(buffer, 0xa5, sizeof buffer);
    bad_surfaces();
    for (int i = 0; i < KZ_RECIPE_COUNT; i++) {
        assert(kz_recipe_name(i));
        for (int j = 0; j < KZ_THUMB_W * KZ_THUMB_H; j++)
            thumbs.slot[i][j] = 0xff000000u | ((unsigned)i << 16) | j;
    }
    struct kz_menu m = {0};
    kz_menu_press(&m, KZ_QUICK_MENU);
    check_frame(&m);
    unsigned open_writes = strip.writes;
    assert(reference[KZ_TILE_Y * KZ_STRIP_W + KZ_TILE_X - 1] == 0xff22daffu);
    int row = KZ_TILE_Y + 36;
    assert(reference[row * KZ_STRIP_W + KZ_TILE_X] == thumbs.slot[0][36 * KZ_THUMB_W]);
    check_frame(&m);
    assert(!strip.count && !strip.writes);
    unsigned maximum = 0;
    for (int i = 0; i < KZ_RECIPE_COUNT * 2; i++) {
        kz_menu_press(&m, i < KZ_RECIPE_COUNT ? KZ_DIAL_RIGHT : KZ_DIAL_LEFT);
        check_frame(&m);
        assert(strip.count == 3 && strip.writes < KZ_STRIP_W * KZ_STRIP_H / 3);
        if (strip.writes > maximum)
            maximum = strip.writes;
    }
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    uint32_t token = kz_menu_request(&m);
    kz_menu_press(&m, KZ_MENU_OK);
    check_frame(&m);
    kz_menu_complete(&m, token, false);
    check_frame(&m);
    assert(m.failed && strip.count == 1);
    kz_menu_press(&m, KZ_MENU_OK);
    token = kz_menu_request(&m);
    kz_menu_complete(&m, token, true);
    // The caller can coalesce a close and reopen before the next display tick.
    kz_menu_press(&m, KZ_QUICK_MENU);
    check_frame(&m);
    assert(m.committed == 1);
    kz_menu_press(&m, KZ_DISP_BACK);
    check_frame(&m);
    for (int i = 0; i < KZ_STRIP_W * KZ_STRIP_H; i++)
        assert(reference[i] == 0);
    printf("PASS  Q strip: %u pixel writes on open, %u max per dial step, 0 idle\n",
           open_writes, maximum);
    return 0;
}
