#include "menu.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>

static uint32_t request(struct kz_menu *m, int slot)
{
    uint32_t token = kz_menu_request(m);
    assert(token && m->busy && m->target == slot);
    assert(kz_menu_request(m) == 0);
    return token;
}

static void browse_and_commit(void)
{
    struct kz_menu m = {0};
    assert(!kz_menu_press(&m, KZ_DIAL_LEFT));
    assert(!kz_menu_press(&m, KZ_MENU_OK));
    assert(kz_menu_press(&m, KZ_QUICK_MENU));
    assert(m.mode == KZ_BROWSING && kz_menu_request(&m) == 0);
    assert(kz_menu_press(&m, KZ_MENU_OK));
    assert(m.mode == KZ_SHOOTING && kz_menu_request(&m) == 0);
    kz_menu_press(&m, KZ_QUICK_MENU);
    assert(!kz_menu_press(&m, KZ_UNMAPPED));
    kz_menu_press(&m, KZ_DIAL_LEFT);
    uint32_t token = request(&m, KZ_RECIPE_COUNT - 1);
    kz_menu_complete(&m, token, true);
    assert(m.applied == KZ_RECIPE_COUNT - 1 && m.committed == 0);
    assert(kz_menu_press(&m, KZ_DIAL_PRESS));
    assert(m.mode == KZ_SHOOTING && m.committed == m.applied);

    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    token = request(&m, 0);
    kz_menu_complete(&m, token, true);
    assert(kz_menu_press(&m, KZ_QUICK_MENU));
    assert(m.mode == KZ_SHOOTING && m.selected == KZ_RECIPE_COUNT - 1);
    token = request(&m, m.committed);
    kz_menu_complete(&m, token, true);
    assert(m.applied == m.committed && !m.busy);
}

static void rapid_turns(void)
{
    struct kz_menu m = {0};
    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    uint32_t first = request(&m, 1);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    kz_menu_press(&m, KZ_DIAL_LEFT);
    assert(m.selected == 2 && m.target == 1 && kz_menu_request(&m) == 0);
    kz_menu_press(&m, KZ_MENU_OK);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    assert(m.mode == KZ_CONFIRMING && m.selected == 2 && m.committed == 0);
    kz_menu_complete(&m, first, false); // Failure of a superseded preview.
    assert(!m.failed);
    uint32_t latest = request(&m, 2);
    kz_menu_complete(&m, first, true); // Late duplicate.
    assert(m.busy && m.applied == 0 && m.committed == 0);
    kz_menu_complete(&m, latest, true);
    assert(m.mode == KZ_SHOOTING && m.committed == 2 && m.applied == 2);
    assert(kz_menu_request(&m) == 0);
}

static void interrupt(enum kz_control button, bool confirming)
{
    struct kz_menu m = {0};
    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    uint32_t first = request(&m, 1);
    if (confirming)
        kz_menu_press(&m, KZ_MENU_OK);
    assert(kz_menu_press(&m, button) == (button == KZ_DISP_BACK));
    assert(m.mode == KZ_SHOOTING && m.selected == 0 && m.busy);
    kz_menu_complete(&m, first, true);
    assert(m.committed == 0 && m.applied == 1);
    uint32_t restore = request(&m, 0);
    kz_menu_complete(&m, restore, true);
    assert(m.mode == KZ_SHOOTING && m.applied == 0 && kz_menu_request(&m) == 0);
}

static void reverse_then_confirm(void)
{
    struct kz_menu m = {.serial = UINT32_MAX};
    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    uint32_t first = request(&m, 1);
    kz_menu_press(&m, KZ_DIAL_LEFT);
    kz_menu_press(&m, KZ_MENU_OK);
    assert(m.mode == KZ_CONFIRMING && m.selected == m.applied);
    kz_menu_complete(&m, first, true);
    uint32_t restore = request(&m, 0);
    kz_menu_complete(&m, restore, true);
    assert(m.mode == KZ_SHOOTING && m.applied == 0);
}

static void failures(void)
{
    struct kz_menu m = {0};
    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    uint32_t token = request(&m, 1);
    kz_menu_press(&m, KZ_MENU_OK);
    kz_menu_complete(&m, token, false);
    assert(m.mode == KZ_BROWSING && m.failed && m.committed == 0 && m.applied == 0);
    assert(kz_menu_request(&m) == 0);
    kz_menu_press(&m, KZ_MENU_OK);
    token = request(&m, 1);
    kz_menu_complete(&m, token, true);
    assert(!m.failed && m.committed == 1);

    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    token = request(&m, 2);
    kz_menu_complete(&m, token, true);
    kz_menu_press(&m, KZ_DISP_BACK);
    token = request(&m, 1);
    kz_menu_complete(&m, token, false);
    assert(m.failed && m.applied == 2 && m.committed == 1 && !kz_menu_request(&m));
    assert(!kz_menu_press(&m, KZ_SHUTTER_HALF));
    kz_menu_press(&m, KZ_QUICK_MENU);
    token = request(&m, 1);
    kz_menu_complete(&m, token, true);
    assert(!m.failed && m.applied == 1);
}

int test_menu(void)
{
    browse_and_commit();
    rapid_turns();
    interrupt(KZ_DISP_BACK, true);
    interrupt(KZ_SHUTTER_HALF, false);
    interrupt(KZ_SHUTTER_HALF, true);
    interrupt(KZ_SHUTTER_FULL, false);
    reverse_then_confirm();
    failures();
    puts("PASS  Q menu selection, preview, confirmation and recovery (host)");
    return 0;
}
