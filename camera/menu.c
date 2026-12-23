#include "menu.h"

static void confirm_if_ready(struct kz_menu *menu)
{
    // An older request can still change the image even when selected == applied.
    if (menu->mode == KZ_CONFIRMING && !menu->busy && menu->applied == menu->selected) {
        menu->committed = menu->selected;
        menu->mode = KZ_SHOOTING;
    }
}

bool kz_menu_press(struct kz_menu *menu, enum kz_control control)
{
    if (menu->mode == KZ_SHOOTING) {
        if (control != KZ_QUICK_MENU)
            return false;
        menu->mode = KZ_BROWSING;
        menu->failed = false; // Reopening also retries a failed restore.
        return true;
    }

    switch (control) {
    case KZ_QUICK_MENU:
    case KZ_DISP_BACK:
    case KZ_SHUTTER_HALF:
    case KZ_SHUTTER_FULL:
        menu->mode = KZ_SHOOTING;
        menu->selected = menu->committed;
        menu->failed = false;
        return control == KZ_DISP_BACK || control == KZ_QUICK_MENU;

    case KZ_DIAL_LEFT:
    case KZ_DIAL_RIGHT:
        if (menu->mode == KZ_BROWSING) {
            // Explicit wrap avoids an ARM runtime division helper.
            int next = menu->selected + (control == KZ_DIAL_RIGHT ? 1 : -1);
            if (next < 0)
                next = KZ_RECIPE_COUNT - 1;
            if (next == KZ_RECIPE_COUNT)
                next = 0;
            menu->selected = (uint8_t)next;
            menu->failed = false;
        }
        return true;

    case KZ_MENU_OK:
    case KZ_DIAL_PRESS:
        menu->mode = KZ_CONFIRMING;
        menu->failed = false;
        confirm_if_ready(menu);
        return true;

    default:
        return false;
    }
}

uint32_t kz_menu_request(struct kz_menu *menu)
{
    if (menu->busy || menu->failed || menu->selected == menu->applied)
        return 0;

    menu->target = menu->selected;
    menu->busy = true;
    if (++menu->serial == 0)
        ++menu->serial; // Zero always means no work.
    return menu->serial;
}

void kz_menu_complete(struct kz_menu *menu, uint32_t token, bool success)
{
    if (!menu->busy || token != menu->serial)
        return;

    menu->busy = false;
    if (success) {
        menu->applied = menu->target;
    } else if (menu->target == menu->selected) {
        // Superseded failures are harmless. Stop on a current failure until
        // the user retries, changes selection or dismisses the menu.
        menu->failed = true;
        if (menu->mode == KZ_CONFIRMING)
            menu->mode = KZ_BROWSING;
    }
    confirm_if_ready(menu);
}
