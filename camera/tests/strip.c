#include "strip.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { STRIDE = KZ_STRIP_W + 9, GUARD = 17, N = STRIDE * KZ_STRIP_H };
static uint32_t buffer[GUARD + N + GUARD], reference[KZ_STRIP_W * KZ_STRIP_H];
static struct kz_thumbnails thumbs;
static struct kz_strip strip;
static struct kz_dials dials;
static const struct kz_surface surface = {
    buffer + GUARD, N, KZ_STRIP_W, KZ_STRIP_H, STRIDE
};

static void check_frame(const struct kz_menu *m)
{
    struct kz_strip fresh = {.notice = strip.notice, .saving = strip.saving, .seconds = strip.seconds};
    struct kz_surface expected = {
        reference, KZ_STRIP_W * KZ_STRIP_H, KZ_STRIP_W, KZ_STRIP_H, KZ_STRIP_W
    };
    assert(kz_draw_strip(&fresh, &expected, m, &dials, &thumbs));
    assert(kz_draw_strip(&strip, &surface, m, &dials, &thumbs));
    assert(strip.count <= KZ_DIRTY_MOST);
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
    assert(!kz_draw_strip(&strip, &bad, &m, &dials, &thumbs));
    bad = surface;
    bad.stride = KZ_STRIP_W - 1;
    assert(!kz_draw_strip(&strip, &bad, &m, &dials, &thumbs));
    bad.stride = SIZE_MAX;
    assert(!kz_draw_strip(&strip, &bad, &m, &dials, &thumbs));
    bad = surface;
    bad.height--;
    assert(!kz_draw_strip(&strip, &bad, &m, &dials, &thumbs));
    for (int i = 0; i < KZ_ROWS; i++) {
        m = (struct kz_menu){.mode = KZ_BROWSING};
        m.selected[i] = (uint8_t)kz_row_count(i);
        assert(!kz_draw_strip(&strip, &surface, &m, &dials, &thumbs));
    }
    m = (struct kz_menu){.row = KZ_ROWS};
    assert(!kz_draw_strip(&strip, &surface, &m, &dials, &thumbs));
    m.row = 0;
    dials.speed = KZ_SPEED_COUNT;
    assert(!kz_draw_strip(&strip, &surface, &m, &dials, &thumbs));
    dials = (struct kz_dials){.compensation = 10};
    assert(!kz_draw_strip(&strip, &surface, &m, &dials, &thumbs));
    dials.compensation = 0;
    assert(!strip.valid);
}

static uint32_t at(int x, int y) { return reference[y * KZ_STRIP_W + x]; }

// The mark under column i of the open row: 0 none, 1 kept, 2 on trial.
static int mark(int i)
{
    uint32_t color = at(KZ_CELL_X + i * KZ_CELL_STEP + KZ_CELL_W / 2, 120);
    assert(color == 0xff000000u || color == 0xffffffffu || color == 0xff136affu);
    return color == 0xffffffffu ? 1 : color == 0xff136affu ? 2 : 0;
}

static void shooting_line(void)
{
    struct kz_menu m = {0};
    static uint32_t before[KZ_STRIP_W * KZ_STRIP_H];
    check_frame(&m);
    for (int y = 0; y < KZ_STRIP_H; y++) // Black that only ever gets stronger, clear above.
        assert(at(0, y) == (at(0, y) & 0xff000000u) && (y < 60 ? !at(0, y) : at(0, y) >= at(0, y - 1)));
    for (int speed = 1; speed < KZ_SPEED_COUNT; speed++)
        for (int thirds = -9; thirds <= 9; thirds++) {
            memcpy(before, reference, sizeof before);
            dials = (struct kz_dials){.speed = (uint8_t)speed, .compensation = (int8_t)thirds};
            check_frame(&m);
            assert(strip.count == 1 && memcmp(before, reference, sizeof before));
        }
    memcpy(before, reference, sizeof before);
    m.committed[KZ_DRIVE] = m.selected[KZ_DRIVE] = 2;
    check_frame(&m);
    assert(memcmp(before, reference, sizeof before));
    check_frame(&m);
    assert(!strip.count && !strip.writes);
    memcpy(before, reference, sizeof before);
    for (strip.notice = KZ_NOTICE_COUNT; strip.notice--;) {
        check_frame(&m);
        assert(strip.count == 1 && !memcmp(before, reference, sizeof before) == !strip.notice);
        if (!strip.notice) break;
    }
    // How many are waiting does not matter. A notice comes first.
    strip.saving = 1;
    check_frame(&m);
    assert(strip.count == 1 && memcmp(before, reference, sizeof before));
    strip.saving = 3;
    check_frame(&m);
    assert(!strip.count && !strip.writes);
    memcpy(before, reference, sizeof before);
    strip.notice = KZ_NOT_TAKEN;
    check_frame(&m);
    assert(strip.count == 1 && memcmp(before, reference, sizeof before));
    strip.notice = KZ_NO_NOTICE;
    check_frame(&m);
    assert(strip.count == 1 && !memcmp(before, reference, sizeof before));
    strip.saving = 0;
    // An hour at most, in the place of the speed and in no other.
    dials.speed = KZ_SPEED_T;
    dials.compensation = -9;
    check_frame(&m);
    memcpy(before, reference, sizeof before);
    static const uint16_t times[] = {1, 59, 3600};
    for (int i = 0; i < 3; i++) {
        strip.seconds = times[i];
        check_frame(&m);
        assert(strip.count == 1 && strip.writes < 7000);
        for (int y = 0; y < KZ_STRIP_H; y++)
            for (int x = 0; x < KZ_STRIP_W; x++)
                assert((x >= KZ_MARGIN && x < KZ_CELL_X && y >= 112) || at(x, y) == before[y * KZ_STRIP_W + x]);
    }
    strip.seconds = 0;
    check_frame(&m);
    assert(strip.count == 1 && !memcmp(before, reference, sizeof before));
    // An aperture takes the next column. The speed and the look stay where they are, and neither the timer nor a burst reaches the look.
    static const uint16_t apertures[] = {95, 120, 140, 560, 640, 710, 1000, 2200};
    static uint32_t last[KZ_STRIP_W * KZ_STRIP_H];
    memcpy(last, before, sizeof last);
    for (int i = 0; i < 8; i++) {
        dials.aperture = apertures[i];
        check_frame(&m);
        assert(strip.count == 1 && memcmp(last, reference, sizeof last));
        memcpy(last, reference, sizeof last);
        for (int y = 0; y < KZ_STRIP_H; y++)
            for (int x = 0; x < KZ_STRIP_W; x++)
                assert((x >= KZ_CELL_X && x < KZ_CELL_X + 5 * KZ_CELL_STEP && y >= 112) || at(x, y) == before[y * KZ_STRIP_W + x]);
    }
    dials.aperture = 0;
    check_frame(&m);
    assert(strip.count == 1 && !memcmp(before, reference, sizeof before));
    strip.notice = KZ_NOTICE_COUNT;
    assert(!kz_draw_strip(&strip, &surface, &m, &dials, &thumbs));
    strip.notice = KZ_NO_NOTICE;
    dials = (struct kz_dials){0};
}

int test_strip(void)
{
    memset(buffer, 0xa5, sizeof buffer);
    bad_surfaces();
    for (int i = 0; i < KZ_RECIPE_COUNT; i++) {
        assert(kz_choice_name(KZ_LOOK, i));
        for (int j = 0; j < KZ_THUMB_W * KZ_THUMB_H; j++)
            thumbs.slot[i][j] = 0xff000000u | ((unsigned)i << 16) | j;
    }
    shooting_line();
    struct kz_menu m = {0};
    kz_menu_press(&m, KZ_QUICK_MENU);
    check_frame(&m);
    unsigned open_writes = strip.writes;
    assert(mark(0) == 1 && !mark(1));
    assert(at(KZ_CELL_X, KZ_CELL_Y + 40) == thumbs.slot[0][40 * KZ_THUMB_W]);
    assert(at(KZ_STRIP_W - KZ_MARGIN - 1, KZ_CELL_Y) == thumbs.slot[6][KZ_THUMB_W - 1]);
    check_frame(&m);
    assert(!strip.count && !strip.writes);
    unsigned maximum = 0;
    // Each choice keeps to its own column, so the gaps between them stay black.
    for (int row = 1; row < KZ_ROWS; row++) {
        struct kz_menu open = {.mode = KZ_BROWSING, .row = (uint8_t)row};
        check_frame(&open);
        for (int i = 0; i < (int)kz_row_count(row); i++)
            for (int y = KZ_CELL_Y; y < KZ_STRIP_H; y++)
                for (int x = KZ_CELL_X + i * KZ_CELL_STEP + KZ_CELL_W; x < KZ_CELL_X + (i + 1) * KZ_CELL_STEP; x++)
                    assert(at(x, y) == 0xff000000u);
    }
    check_frame(&m);
    for (int row = 0; row < KZ_ROWS; row++) {
        int count = (int)kz_row_count(row);
        for (int i = 0; i < count * 2; i++) {
            int before = m.selected[row];
            kz_menu_press(&m, i < count ? KZ_DIAL_RIGHT : KZ_DIAL_LEFT);
            check_frame(&m);
            assert(strip.count == (before == m.selected[row] ? 0 : row == KZ_LOOK ? 3 : 2));
            assert(strip.writes < KZ_STRIP_W * KZ_STRIP_H / 3);
            for (int j = 0; j < count; j++)
                assert(mark(j) == (j == m.committed[row] ? 1 : j == m.selected[row] ? 2 : 0));
            if (strip.writes > maximum)
                maximum = strip.writes;
        }
        kz_menu_press(&m, KZ_DOWN);
        check_frame(&m);
        assert(strip.count == (row < KZ_ROWS - 1));
    }
    kz_menu_press(&m, KZ_DISP_BACK);
    kz_menu_press(&m, KZ_QUICK_MENU);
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
    assert(m.committed[KZ_LOOK] == 1 && mark(1) == 1);
    kz_menu_press(&m, KZ_DISP_BACK);
    check_frame(&m);
    assert(!at(KZ_CELL_X, 0)); // The picture again.
    printf("PASS  Strip: %u pixel writes to open Q, %u at most for a dial step, 0 idle\n",
           open_writes, maximum);
    return 0;
}
