#include "menu.h"

unsigned kz_row_count(unsigned row)
{
    static const uint8_t counts[KZ_ROWS] = {KZ_RECIPE_COUNT, KZ_ISO_COUNT, KZ_DRIVE_COUNT, KZ_FRAMES};
    return row < KZ_ROWS ? counts[row] : 0;
}

static void copy_rows(uint8_t *to, const uint8_t *from)
{
    for (int i = 0; i < KZ_ROWS; i++)
        to[i] = from[i];
}

static void confirm_if_ready(struct kz_menu *menu)
{
    // An older request can still change the image even when selected == applied.
    if (menu->mode == KZ_CONFIRMING && !menu->busy && menu->applied == menu->selected[KZ_LOOK]) {
        copy_rows(menu->committed, menu->selected);
        menu->mode = KZ_SHOOTING;
    }
}

bool kz_menu_press(struct kz_menu *menu, enum kz_control control)
{
    if (menu->mode == KZ_SHOOTING) {
        if (control != KZ_QUICK_MENU)
            return false;
        menu->mode = KZ_BROWSING;
        menu->row = KZ_LOOK;
        menu->failed = false; // Reopening also retries a failed restore.
        return true;
    }

    switch (control) {
    case KZ_QUICK_MENU:
    case KZ_DISP_BACK:
    case KZ_SHUTTER_HALF:
    case KZ_SHUTTER_FULL:
        menu->mode = KZ_SHOOTING;
        copy_rows(menu->selected, menu->committed);
        menu->failed = false;
        return control == KZ_DISP_BACK || control == KZ_QUICK_MENU;

    case KZ_DIAL_LEFT:
    case KZ_DIAL_RIGHT:
        if (menu->mode == KZ_BROWSING) {
            // Looks go around. The others are scales, with ends to turn against.
            int count = (int)kz_row_count(menu->row), last = count - 1;
            int next = menu->selected[menu->row] + (control == KZ_DIAL_RIGHT ? 1 : -1);
            if (next < 0)
                next = menu->row == KZ_LOOK ? last : 0;
            if (next == count)
                next = menu->row == KZ_LOOK ? 0 : last;
            menu->selected[menu->row] = (uint8_t)next;
            menu->failed = false;
        }
        return true;

    case KZ_UP:
    case KZ_DOWN:
        if (menu->mode == KZ_BROWSING && control == KZ_UP && menu->row > 0)
            menu->row--;
        if (menu->mode == KZ_BROWSING && control == KZ_DOWN && menu->row < KZ_VISIBLE_ROWS - 1)
            menu->row++;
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
    if (menu->busy || menu->failed || menu->selected[KZ_LOOK] == menu->applied)
        return 0;

    menu->target = menu->selected[KZ_LOOK];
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
    } else if (menu->target == menu->selected[KZ_LOOK]) {
        // Superseded failures are harmless. Stop on a current failure until
        // the user retries, changes selection or dismisses the menu.
        menu->failed = true;
        if (menu->mode == KZ_CONFIRMING) {
            menu->mode = KZ_BROWSING;
            menu->row = KZ_LOOK; // Where the message is.
        }
    }
    confirm_if_ready(menu);
}
