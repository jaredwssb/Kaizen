// Additional fictional devices for the card experiment. The sector port
// accepts reads only. Preference slots are independent of the card.
#include "media/jpeg.h"
#include "media/preferences.h"

static struct kz_card card;
static struct kz_decoder decoder;
static struct kz_store prefs;
static bool interrupted, mount_error, grid_valid;
static unsigned grid_index;

static bool read_sector(void *device, uint32_t lba, uint8_t *dst)
{
    (void)device;
    if (board->shutter) {
        interrupted = true;
        return false;
    }
    board->destination = (uintptr_t)dst;
    board->sector = lba;
    __asm__ volatile("" ::: "memory");
    return board->success;
}

static void restore(void)
{
    for (unsigned i = 0; i < 2; i++) prefs.slot[i] = board->preferences[i];
    kz_restore(&prefs, &views.kept);
    views.trial = views.kept;
}

static void navigate(enum kz_control key)
{
    interrupted = false;
    if (views.view != KZ_GRID) grid_valid = false;
    if (key == KZ_PLAY && views.view == KZ_LIVE && menu.mode == KZ_SHOOTING)
        mount_error = !kz_scan(&card, read_sector, NULL, board->capacity);
    struct kz_preferences before = views.kept;
    if (!kz_navigate(&views, &menu, key, card.count)) kz_menu_press(&menu, key);
    if (before.files != views.kept.files || before.brightness != views.kept.brightness) {
        unsigned i = kz_save(&prefs, views.kept);
        board->preferences[i] = prefs.slot[i];
        if (board->preferences[i] != prefs.slot[i]) {
            views.kept = before;
            restore();
            views.view = KZ_SETUP;
            views.error = KZ_SAVE_FAILED;
        }
    }
}

static bool prepare_screen(uint32_t *screen)
{
    if (grid_valid && views.view == KZ_GRID && grid_index / KZ_PAGE == views.index / KZ_PAGE) {
        // Only the old underline and counter change within a page.
        struct kz_image old = kz_tile(grid_index, grid_index % KZ_PAGE);
        for (unsigned y = old.y + old.h + 3; y < old.y + old.h + 7; y++)
            for (unsigned x = old.x; x < old.x + old.w; x++) screen[y * 720 + x] = 0xff000000u;
        for (unsigned i = 400 * 720; i < 480 * 720; i++) screen[i] = 0xff000000u;
        grid_index = views.index;
        return true;
    }
    grid_valid = false;
    for (unsigned i = 0; i < 720 * 480; i++) screen[i] = 0xff000000u;
    struct kz_image tile;
    if (mount_error && views.view == KZ_PHOTO) views.error = KZ_CARD_FAILED;
    for (unsigned i = 0; !interrupted && kz_image_at(&views, i, &tile); i++) {
        if (kz_decode(&decoder, &card, &tile, screen)) continue;
        if (views.view != KZ_GRID) views.error = KZ_PHOTO_FAILED;
        for (unsigned y = 0; y < tile.h; y++)
            for (unsigned x = 0; x < tile.w; x++)
                screen[(tile.y + y) * 720 + tile.x + x] = 0xff242424u;
    }
    if (!interrupted) {
        grid_valid = views.view == KZ_GRID;
        grid_index = views.index;
        return true;
    }
    kz_navigate(&views, &menu, KZ_SHUTTER_HALF, 0);
    kz_menu_press(&menu, KZ_SHUTTER_HALF);
    return false;
}
