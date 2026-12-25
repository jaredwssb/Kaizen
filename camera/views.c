#include "views.h"

// One step along a scale with ends.
static int step(int value, int turn, int least, int most)
{
    return value + turn < least || value + turn > most ? value : value + turn;
}

bool kz_navigate(struct kz_views *v, const struct kz_menu *menu, enum kz_control key, uint16_t count)
{
    v->error = KZ_NO_ERROR;
    bool ok = key == KZ_MENU_OK || key == KZ_DIAL_PRESS;
    int turn = (key == KZ_DIAL_RIGHT) - (key == KZ_DIAL_LEFT);
    int vertical = (key == KZ_DOWN) - (key == KZ_UP);
    if (key == KZ_SHUTTER_HALF || key == KZ_SHUTTER_FULL) {
        v->view = KZ_LIVE;
        v->trial = v->kept;
        v->erase = false;
        return false;
    }
    switch (v->view) {
    case KZ_LIVE:
        if (menu->mode != KZ_SHOOTING) return false;
        if (key == KZ_PLAY) {
            v->index = 0;
            v->count = count;
            v->view = KZ_PHOTO;
        } else if (key == KZ_MENU_OK) {
            v->line = 0;
            v->trial = v->kept;
            v->view = KZ_SETUP;
        } else return false;
        break;
    case KZ_SETUP:
        if (key == KZ_DISP_BACK) {
            v->trial = v->kept;
            v->erase = false;
            v->view = KZ_LIVE;
        } else if (ok && v->line == KZ_SET_ABOUT) {
            v->view = KZ_INFO;
        } else if (ok && v->line < KZ_SET_FORMAT + v->erases) {
            v->kept = v->trial;
            v->erase_now |= v->erase;
            v->erase = false;
            v->view = KZ_LIVE;
        } else if (vertical) {      // away from its line, the card is safe
            v->line = (uint8_t)step(v->line, vertical, 0, KZ_SET_LINES - 1);
            v->erase = false;
        } else if (v->line == KZ_SET_FORMAT) {
            if (turn) v->erase = v->erases && turn > 0;
        } else if (v->line == KZ_SET_FILES) {
            v->trial.files = (uint8_t)step(v->trial.files, turn, 0, 2);
        } else if (v->line == KZ_SET_BRIGHTNESS) {
            v->trial.brightness = (int8_t)step(v->trial.brightness, turn, -2, 2);
        }
        break;
    case KZ_INFO:
        if (ok || key == KZ_DISP_BACK) v->view = KZ_SETUP;
        break;
    default:
        if (key == KZ_PLAY || (key == KZ_DISP_BACK && (!v->count || v->view == KZ_GRID)))
            v->view = KZ_LIVE;
        else if (v->count) {
            if (key == KZ_DISP_BACK)
                v->view = v->view == KZ_DETAIL ? KZ_PHOTO : KZ_GRID;
            else if (ok)
                v->view = v->view == KZ_GRID ? KZ_PHOTO : KZ_DETAIL;
            else {
                int next = v->index + turn + (v->view == KZ_GRID ? vertical * KZ_COLUMNS : 0);
                if (next >= 0 && next < v->count) v->index = (uint16_t)next;
            }
        }
    }
    return true;
}

bool kz_image_at(const struct kz_views *v, unsigned slot, struct kz_image *image)
{
    if (v->index >= v->count) return false;
    if (v->view == KZ_GRID && slot < KZ_PAGE) {
        unsigned index = v->index / KZ_PAGE * KZ_PAGE + slot;
        if (index >= v->count) return false;
        *image = kz_tile(index, slot);
        return true;
    }
    if (!slot && (v->view == KZ_PHOTO || v->view == KZ_DETAIL)) {
        *image = (struct kz_image){v->index, 0, 0, KZ_STRIP_W, KZ_DISPLAY_H, v->view == KZ_DETAIL};
        return true;
    }
    return false;
}
