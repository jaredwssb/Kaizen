// The browser sends controls through the same catalog-backed adapter as the host.
#include "views.h"
#include "xe2_keys.generated.h"

static struct kz_menu menu;
static struct kz_views views;
static uint16_t album_size;

static void press(uint32_t event)
{
    enum kz_control key = kz_xe2_control(event);
    if (!kz_navigate(&views, &menu, key, album_size))
        kz_menu_press(&menu, key);
}

#define EXPORT(name) __attribute__((export_name(#name)))
#define BUTTON(name, event) \
    EXPORT(name) void name(void) { press(event); }

BUTTON(play, XE2_KEY_PLAY)
BUTTON(quick, XE2_KEY_Q)
BUTTON(ok, XE2_KEY_OK)
BUTTON(back, XE2_KEY_DISP_BACK)
BUTTON(left, XE2_KEY_CMDL_LEFT)
BUTTON(right, XE2_KEY_CMDL_RIGHT)
BUTTON(push, XE2_KEY_CMDL_PUSH)
BUTTON(up, XE2_KEY_UP)
BUTTON(down, XE2_KEY_DOWN)
BUTTON(half, XE2_KEY_S1)

EXPORT(count) int count(void) { return KZ_RECIPE_COUNT; }
EXPORT(choices) int choices(void) { return kz_row_count(menu.row); }
EXPORT(crop) uint32_t crop(void)
{
    struct kz_frame f = kz_frame(menu.selected[KZ_FRAME]);
    return (uint32_t)f.w << 16 | f.h;
}
EXPORT(row) int row(void) { return menu.row; }
EXPORT(active) int active(void) { return menu.mode != KZ_SHOOTING; }
EXPORT(confirming) int confirming(void) { return menu.mode == KZ_CONFIRMING; }
EXPORT(selected) int selected(void) { return menu.selected[menu.row]; }
EXPORT(applied) int applied(void) { return menu.applied; }
EXPORT(committed) int committed(void) { return menu.committed[menu.row]; }
EXPORT(busy) int busy(void) { return menu.busy; }
EXPORT(failed) int failed(void) { return menu.failed; }
EXPORT(request) uint32_t request(void) { return kz_menu_request(&menu); }

EXPORT(complete) void complete(uint32_t token, int success)
{
    kz_menu_complete(&menu, token, success != 0);
}

// WebAssembly memory is little endian. Expose the renderer's persistent RGBA
// buffer and its geometry so the host needs no second copy of the layout.
_Static_assert(sizeof(struct kz_rect) == 4 * sizeof(uint16_t), "Unexpected rectangle layout");
static struct kz_strip strip;
static const struct kz_dials dials = {.speed = KZ_SPEED_A};
static struct kz_thumbnails thumbs;
static uint32_t pixels[KZ_STRIP_W * KZ_STRIP_H];
static const uint16_t geometry[] = {
    KZ_STRIP_W, KZ_STRIP_H, KZ_THUMB_W, KZ_THUMB_H, KZ_CELL_X, KZ_CELL_Y, KZ_CELL_STEP
};

EXPORT(layout) const uint16_t *layout(void) { return geometry; }
EXPORT(label) const char *label(unsigned slot) { return kz_choice_name(menu.row, slot); }
EXPORT(thumbnails) struct kz_thumbnails *thumbnails(void) { return &thumbs; }
EXPORT(frame) uint32_t *frame(void) { return pixels; }
EXPORT(dirty) const struct kz_rect *dirty(void) { return strip.dirty; }
EXPORT(draw) int draw(void)
{
    const struct kz_surface surface = {
        pixels, KZ_STRIP_W * KZ_STRIP_H, KZ_STRIP_W, KZ_STRIP_H, KZ_STRIP_W
    };
    if (!kz_draw_strip(&strip, &surface, &menu, &dials, &thumbs))
        __builtin_trap();
    return strip.count;
}

EXPORT(album) void album(uint16_t count) { album_size = count; }
EXPORT(view) int view(void) { return views.view; }
EXPORT(brightness) int brightness(void) { return views.trial.brightness; }
_Static_assert(sizeof(struct kz_image) == 6 * sizeof(uint16_t), "Unexpected image request layout");
EXPORT(picture) const struct kz_image *picture(unsigned slot)
{
    static struct kz_image request;
    return kz_image_at(&views, slot, &request) ? &request : NULL;
}
EXPORT(overlay) uint32_t *overlay(void)
{
    static uint32_t screen[KZ_STRIP_W * KZ_DISPLAY_H];
    const struct kz_surface out = {
        screen, KZ_STRIP_W * KZ_DISPLAY_H, KZ_STRIP_W, KZ_DISPLAY_H, KZ_STRIP_W
    };
    for (size_t i = 0; i < out.capacity; i++) screen[i] = 0;
    if (!kz_draw_view(&views, &out)) __builtin_trap();
    return screen;
}
