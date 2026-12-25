#include "fixture.h"
#include "views.h"

// Fictional peripherals provided by run.py. No physical X-E2 register writes.
struct devices {
    uint32_t ticks, input, present, count, prepare, show;
    uint32_t capacity, destination, sector, success, shutter;
};
static volatile struct devices *const board = (volatile struct devices *)0x30000000;
static volatile uint32_t period = 2; // Exercise the initialized data copy.
static struct kz_views views;
static struct kz_menu menu;
static struct kz_strip strip;
static const struct kz_dials dials;
static struct kz_thumbnails thumbs;
static uint32_t pixels[KZ_STRIP_W * KZ_STRIP_H];

#ifdef KZ_CARD_BOARD
#include "storage.h"
// The compiler clears tables with this, and there is no C library.
void __aeabi_memclr4(void *to, size_t n);
void __aeabi_memclr4(void *to, size_t n)
{
    for (volatile uint8_t *p = to; n--;) *p++ = 0;
}
#else
// A simulated decoder prepares a separate full-screen surface from a bounded
// list. The host copies only decoded pixels. The guest draws the interface.
static void prepare_screen_host(void)
{
    static struct kz_image requests[KZ_PAGE + 1];
    unsigned i = 0;
    while (i < KZ_PAGE && kz_image_at(&views, i, &requests[i])) i++;
    requests[i].w = 0;
    __asm__ volatile("" ::: "memory");
    board->prepare = (uintptr_t)requests;
    __asm__ volatile("" ::: "memory");
}
#endif

static bool review(void)
{
    const struct kz_surface out = {(uint32_t *)0x220000, 720 * 480, 720, 480, 720};
#ifdef KZ_CARD_BOARD
    if (!prepare_screen(out.pixels)) return false;
#else
    prepare_screen_host();
#endif
    if (!kz_draw_view(&views, &out)) __builtin_trap();
    board->show = (uintptr_t)out.pixels;
    return true;
}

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
        enum kz_control key = kz_xe2_control(event);
#ifdef KZ_CARD_BOARD
        navigate(key);
#else
        uint16_t count = key == KZ_PLAY ? board->count : 0;
        if (!kz_navigate(&views, &menu, key, count))
            kz_menu_press(&menu, key);
#endif
        if (views.view != KZ_LIVE && review()) continue;
        uint32_t token = kz_menu_request(&menu);
        if (token)
            kz_menu_complete(&menu, token, true); // Synchronous simulated preview.
        if (!kz_draw_strip(&strip, &surface, &menu, &dials, &thumbs))
            __builtin_trap();
        board->present = (uintptr_t)pixels;
    }
}
