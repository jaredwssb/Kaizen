// The browser sends controls through the same catalog-backed adapter as the host.
#include "menu.h"
#include "xe2_keys.generated.h"

static struct kz_menu menu;

#define EXPORT(name) __attribute__((export_name(#name)))
#define BUTTON(name, event) \
    EXPORT(name) void name(void) { kz_menu_press(&menu, kz_xe2_control(event)); }

BUTTON(quick, XE2_KEY_Q)
BUTTON(ok, XE2_KEY_OK)
BUTTON(back, XE2_KEY_DISP_BACK)
BUTTON(left, XE2_KEY_CMDL_LEFT)
BUTTON(right, XE2_KEY_CMDL_RIGHT)
BUTTON(push, XE2_KEY_CMDL_PUSH)
BUTTON(half, XE2_KEY_S1)

EXPORT(count) int count(void) { return KZ_RECIPE_COUNT; }
EXPORT(active) int active(void) { return menu.mode != KZ_SHOOTING; }
EXPORT(confirming) int confirming(void) { return menu.mode == KZ_CONFIRMING; }
EXPORT(selected) int selected(void) { return menu.selected; }
EXPORT(applied) int applied(void) { return menu.applied; }
EXPORT(committed) int committed(void) { return menu.committed; }
EXPORT(busy) int busy(void) { return menu.busy; }
EXPORT(failed) int failed(void) { return menu.failed; }
EXPORT(request) uint32_t request(void) { return kz_menu_request(&menu); }

EXPORT(complete) void complete(uint32_t token, int success)
{
    kz_menu_complete(&menu, token, success != 0);
}
