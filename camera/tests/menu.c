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
    assert(m.applied == KZ_RECIPE_COUNT - 1 && m.committed[KZ_LOOK] == 0);
    assert(kz_menu_press(&m, KZ_DIAL_PRESS));
    assert(m.mode == KZ_SHOOTING && m.committed[KZ_LOOK] == m.applied);

    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    token = request(&m, 0);
    kz_menu_complete(&m, token, true);
    assert(kz_menu_press(&m, KZ_QUICK_MENU));
    assert(m.mode == KZ_SHOOTING && m.selected[KZ_LOOK] == KZ_RECIPE_COUNT - 1);
    token = request(&m, m.committed[KZ_LOOK]);
    kz_menu_complete(&m, token, true);
    assert(m.applied == m.committed[KZ_LOOK] && !m.busy);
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
    assert(m.selected[KZ_LOOK] == 2 && m.target == 1 && kz_menu_request(&m) == 0);
    kz_menu_press(&m, KZ_MENU_OK);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    assert(m.mode == KZ_CONFIRMING && m.selected[KZ_LOOK] == 2 && m.committed[KZ_LOOK] == 0);
    kz_menu_complete(&m, first, false); // Failure of a superseded preview.
    assert(!m.failed);
    uint32_t latest = request(&m, 2);
    kz_menu_complete(&m, first, true); // Late duplicate.
    assert(m.busy && m.applied == 0 && m.committed[KZ_LOOK] == 0);
    kz_menu_complete(&m, latest, true);
    assert(m.mode == KZ_SHOOTING && m.committed[KZ_LOOK] == 2 && m.applied == 2);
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
    assert(m.mode == KZ_SHOOTING && m.selected[KZ_LOOK] == 0 && m.busy);
    kz_menu_complete(&m, first, true);
    assert(m.committed[KZ_LOOK] == 0 && m.applied == 1);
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
    assert(m.mode == KZ_CONFIRMING && m.selected[KZ_LOOK] == m.applied);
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
    assert(m.mode == KZ_BROWSING && m.failed && m.committed[KZ_LOOK] == 0 && m.applied == 0);
    assert(kz_menu_request(&m) == 0);
    kz_menu_press(&m, KZ_MENU_OK);
    token = request(&m, 1);
    kz_menu_complete(&m, token, true);
    assert(!m.failed && m.committed[KZ_LOOK] == 1);

    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    token = request(&m, 2);
    kz_menu_complete(&m, token, true);
    kz_menu_press(&m, KZ_DISP_BACK);
    token = request(&m, 1);
    kz_menu_complete(&m, token, false);
    assert(m.failed && m.applied == 2 && m.committed[KZ_LOOK] == 1 && !kz_menu_request(&m));
    assert(!kz_menu_press(&m, KZ_SHUTTER_HALF));
    kz_menu_press(&m, KZ_QUICK_MENU);
    token = request(&m, 1);
    kz_menu_complete(&m, token, true);
    assert(!m.failed && m.applied == 1);
}

static void rows(void)
{
    struct kz_menu m = {.committed = {2, 3, 0}, .selected = {2, 3, 0}, .applied = 2};
    static const enum kz_control inert[] = {
        KZ_DIAL_LEFT, KZ_DIAL_RIGHT, KZ_DIAL_PRESS, KZ_UP, KZ_DOWN, KZ_MENU_OK, KZ_DISP_BACK
    };
    for (unsigned i = 0; i < sizeof inert / sizeof *inert; i++) // Nothing by accident while shooting.
        assert(!kz_menu_press(&m, inert[i]) && m.mode == KZ_SHOOTING && m.selected[KZ_LOOK] == 2 &&
               m.selected[KZ_ISO] == 3 && !kz_menu_request(&m));
    kz_menu_press(&m, KZ_QUICK_MENU);
    kz_menu_press(&m, KZ_UP);
    assert(m.row == KZ_LOOK);
    kz_menu_press(&m, KZ_DOWN);
    for (int i = 0; i < KZ_ISO_COUNT; i++)
        kz_menu_press(&m, KZ_DIAL_RIGHT);
    assert(m.selected[KZ_ISO] == KZ_ISO_COUNT - 1 && m.committed[KZ_ISO] == 3 && !kz_menu_request(&m));
    kz_menu_press(&m, KZ_DOWN);
    kz_menu_press(&m, KZ_DOWN);
    assert(m.row == KZ_FRAME);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    kz_menu_press(&m, KZ_UP);
    kz_menu_press(&m, KZ_DIAL_LEFT);
    assert(m.row == KZ_DRIVE && m.selected[KZ_DRIVE] == 0);
    kz_menu_press(&m, KZ_DIAL_RIGHT);
    kz_menu_press(&m, KZ_MENU_OK); // Keeps every row.
    assert(m.mode == KZ_SHOOTING && m.committed[KZ_LOOK] == 2 &&
           m.committed[KZ_ISO] == KZ_ISO_COUNT - 1 && m.committed[KZ_DRIVE] == 1 && m.committed[KZ_FRAME] == KZ_HALF);
    kz_menu_press(&m, KZ_QUICK_MENU);
    assert(m.row == KZ_LOOK);
    kz_menu_press(&m, KZ_DOWN);
    kz_menu_press(&m, KZ_DIAL_LEFT);
    kz_menu_press(&m, KZ_SHUTTER_HALF); // Undoes every row.
    assert(m.mode == KZ_SHOOTING && m.selected[KZ_ISO] == KZ_ISO_COUNT - 1);
}

int test_menu(void)
{
    rows();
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
