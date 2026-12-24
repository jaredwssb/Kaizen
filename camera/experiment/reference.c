// Produce a fresh native frame from an independently specified visible state.
#include "fixture.h"

#include <stdio.h>
#include <stdlib.h>

static struct kz_thumbnails thumbs;
static uint32_t pixels[KZ_STRIP_W * KZ_STRIP_H];

int main(int argc, char **argv)
{
    struct kz_strip strip = {0};
    struct kz_menu menu = {0};
    const struct kz_dials dials = {0};
    const struct kz_surface surface = {
        pixels, KZ_STRIP_W * KZ_STRIP_H, KZ_STRIP_W, KZ_STRIP_H, KZ_STRIP_W
    };
    if (argc != 5) // Open, row, then its selected and committed choices.
        return 1;
    menu.mode = atoi(argv[1]) ? KZ_BROWSING : KZ_SHOOTING;
    menu.row = atoi(argv[2]);
    menu.selected[menu.row] = atoi(argv[3]);
    menu.committed[menu.row] = atoi(argv[4]);
    prepare(&thumbs);
    if (!kz_draw_strip(&strip, &surface, &menu, &dials, &thumbs))
        return 1;
    return fwrite(pixels, sizeof pixels, 1, stdout) != 1;
}
