#include "fixture.h"

// Fictional peripherals provided by run.py. No physical X-E2 register writes.
struct devices {
    uint32_t ticks, input, present;
};
static volatile struct devices *const board = (volatile struct devices *)0x30000000;
static volatile uint32_t period = 2; // Exercise the initialized data copy.
static struct kz_menu menu;
static struct kz_strip strip;
static const struct kz_dials dials;
static struct kz_thumbnails thumbs;
static uint32_t pixels[KZ_STRIP_W * KZ_STRIP_H];

void run(void)
{
    const struct kz_surface surface = {
        pixels, KZ_STRIP_W * KZ_STRIP_H, KZ_STRIP_W, KZ_STRIP_H, KZ_STRIP_W
    };
    if (period != 2 || menu.mode != KZ_SHOOTING || strip.valid)
        __builtin_trap();

    prepare(&thumbs);
    uint32_t last = board->ticks;
    for (;;) {
        uint32_t now = board->ticks;
        if (now - last < period)
            continue;
        last = now;
        uint32_t event = board->input;
        if (!event)
            continue;
        kz_menu_press(&menu, kz_xe2_control(event));
        uint32_t token = kz_menu_request(&menu);
        if (token)
            kz_menu_complete(&menu, token, true); // Synchronous simulated preview.
        if (!kz_draw_strip(&strip, &surface, &menu, &dials, &thumbs))
            __builtin_trap();
        board->present = (uintptr_t)pixels;
    }
}
