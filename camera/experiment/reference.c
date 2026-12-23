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
    const struct kz_surface surface = {
        pixels, KZ_STRIP_W * KZ_STRIP_H, KZ_STRIP_W, KZ_STRIP_H, KZ_STRIP_W
    };
    if (argc == 3) {
        menu.mode = KZ_BROWSING;
        menu.selected = atoi(argv[1]) - 1;
        menu.committed = atoi(argv[2]) - 1;
    } else if (argc != 1) {
        return 1;
    }
    prepare(&thumbs);
    if (!kz_draw_strip(&strip, &surface, &menu, &thumbs))
        return 1;
    return fwrite(pixels, sizeof pixels, 1, stdout) != 1;
}
