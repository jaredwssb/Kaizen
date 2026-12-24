/* The Q menu on the panel of an X-E2 4.11 that Kaizen holds: the dial and buttons from their
 * pins, the strip over Fuji's frozen screen. Q opens and closes, the dial selects, pressing it
 * or MENU/OK confirms, DISP/BACK cancels. The live picture changes with the selection; photos do not. */
#include "../strip.c"
#include "../menu.c"
#include "look.h"

enum { W = 720, H = 480, STRIP_Y = H - KZ_STRIP_H, STRIP = W * KZ_STRIP_H };
#define PORT(n) REG(0xfff89014u + (n) * 0x40u)
#define VOLTAGE(n) REG(0xfff8a030u + (n) * 4)  /* the converter runs by itself: 0 to 1023 */
#define FRAME_POINTER REG(0x40c7c1f4u)
#define ROOM ((uint32_t *)0x400000)         /* RAM that stock never loads or touches */

struct ui {
    struct clock *clock;
    struct kz_menu menu;
    struct kz_strip strip;
    struct look_state look;
    uint32_t opens;                         /* when the menu can open, if it is opening */
    int row;                                /* of the small pictures, 0 before the scene is taken */
    bool opening;
    volatile uint32_t *panel;
    uint32_t held, candidate, since;        /* buttons: accepted, last seen and from when */
    uint32_t phase, steps, presses;
    int turned, clicks;                     /* quarter turns so far; whole clicks not yet handled */
    enum kz_control remote;                 /* one press from the host */
    bool redraw;
};
#define UI_DRAWN ROOM
#define UI_SAVED (ROOM + STRIP)
#define UI_PICTURES ((struct kz_thumbnails *)(ROOM + 2 * STRIP))
_Static_assert(2 * STRIP * 4 + sizeof(struct kz_thumbnails) <= 0x240000, "must fit the unused RAM");

/* Bits: 0 Q, 1 dial press, 2 shutter half, 3 shutter full, 4 Fn2, 5 MENU/OK, 6 DISP/BACK. Pins
 * read low when pressed. The last two share one voltage with AE-L and AF-L; the ranges are Fuji's. */
static uint32_t ui_buttons(void)
{
    uint32_t zero = ~PORT(0), two = ~PORT(2), four = ~PORT(4), shared = VOLTAGE(9);
    return (four >> 5 & 1) | (zero >> 10 & 1) << 1 | (zero >> 2 & 1) << 2 | (zero >> 3 & 1) << 3 |
           (two >> 9 & 1) << 4 | (uint32_t)(shared < 256) << 5 |
           (uint32_t)(shared >= 597 && shared < 725) << 6;
}

/* Follow the two-wire dial. A click ends at rest, with both wires high. */
static void ui_dial(struct ui *u)
{
    /* quarter turns, indexed by previous phase * 4 + phase */
    static const signed char quarter[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };
    uint32_t next = PORT(3) >> 8 & 3;
    if (next == u->phase)
        return;
    u->turned += quarter[u->phase << 2 | next];
    u->phase = next;
    if (next == 3) {
        if (u->turned >= 2) u->clicks++;
        else if (u->turned <= -2) u->clicks--;
        u->turned = 0;
    }
}

/* The small pictures need the scene in color, so black and white gives way for a moment. */
static void ui_open(struct ui *u, uint32_t ms)
{
    bool wait = u->look.on && !look_reversible(&u->look);
    if (wait)
        look_show(&u->look, 0);
    u->opens = ms + (wait ? LOOK_SHOWS : 0);
    u->row = 0;
    u->opening = true;
}

/* With Fuji paused. False if its screen is not where it should be. */
static bool ui_start(struct ui *u, struct clock *c)
{
    uint32_t frame = FRAME_POINTER & 0x3fffffff;
    if (frame < 0x2000000 || frame > 0x4000000)
        return false;
    *u = (struct ui){ .clock = c, .panel = (volatile uint32_t *)(frame | 0x40000000) + STRIP_Y * W,
                      .phase = PORT(3) >> 8 & 3, .remote = KZ_UNMAPPED, .redraw = true };
    u->held = u->candidate = ui_buttons();
    look_start(&u->look);
    for (int i = 0; i < STRIP; i++) {
        UI_SAVED[i] = u->panel[i];
        if (i % W == 0) tick(c);
    }
    u->opens = tick(c) + LOOK_SHOWS;            /* show that Kaizen is here */
    u->opening = true;
    return true;
}

/* Kaizen draws 0xAABBGGRR; the panel takes 0xRRGGBBAA. Keeps an eye on the dial and
 * the clock meanwhile. */
static void ui_show(struct ui *u, struct kz_rect r, bool open)
{
    for (int y = r.y; y < r.y + r.h; y++) {
        for (int at = y * W + r.x, end = at + r.w; at < end; at++)
            u->panel[at] = open ? __builtin_bswap32(UI_DRAWN[at]) : UI_SAVED[at];
        ui_dial(u);
        tick(u->clock);
    }
}

static void ui_control(struct ui *u, enum kz_control control)
{
    uint32_t token;
    if (u->menu.mode == KZ_SHOOTING && control == KZ_QUICK_MENU) {
        if (!u->opening)
            ui_open(u, u->clock->ms);
        return;
    }
    kz_menu_press(&u->menu, control);
    while ((token = kz_menu_request(&u->menu))) {
        if (u->look.on)
            look_show(&u->look, u->menu.target);
        kz_menu_complete(&u->menu, token, u->look.on);
    }
    u->redraw = true;
}

/* Take the scene, then make one row of the small pictures per call, then open. */
static void ui_opening(struct ui *u)
{
    if (!u->row && look_reversible(&u->look)) {
        look_take(&u->look);
        if (u->look.shown != u->menu.committed)
            look_show(&u->look, u->menu.committed);
    } else if (!u->row) {
        uint32_t *pixel = UI_PICTURES->slot[0];
        for (uint32_t i = 0; i < sizeof(struct kz_thumbnails) / 4; i++) pixel[i] = 0xff404040;
        u->row = KZ_THUMB_H;
    }
    if (u->row < KZ_THUMB_H)
        look_row(&u->look, UI_PICTURES, u->row++);
    if (u->row < KZ_THUMB_H)
        return;
    u->opening = false;
    kz_menu_press(&u->menu, KZ_QUICK_MENU);
    u->strip.valid = false;                     /* new small pictures */
    u->redraw = true;
}

/* True when the user wants Fuji back: the shutter or Fn2 (trash) button. */
static bool ui_step(struct ui *u, uint32_t ms)
{
    uint32_t now = ui_buttons();
    ui_dial(u);
    for (; u->clicks && !u->opening; u->clicks += u->clicks > 0 ? -1 : 1, u->steps++)
        ui_control(u, u->clicks > 0 ? KZ_DIAL_RIGHT : KZ_DIAL_LEFT);
    if (now != u->candidate) {
        u->candidate = now;
        u->since = ms;
    } else if (now != u->held && ms - u->since >= 8) {  /* steady for 8 ms */
        uint32_t pressed = now & ~u->held;
        u->held = now;
        if (pressed) u->presses++;
        if (pressed & 0x1c) return true;
        if (pressed & 1) ui_control(u, KZ_QUICK_MENU);
        else if (pressed & 2) ui_control(u, KZ_DIAL_PRESS);
        else if (pressed & 0x20) ui_control(u, KZ_MENU_OK);
        else if (pressed & 0x40) ui_control(u, KZ_DISP_BACK);
    }
    if (u->remote != KZ_UNMAPPED) {
        enum kz_control control = u->remote;
        u->remote = KZ_UNMAPPED;
        if (control == KZ_SHUTTER_HALF) return true;
        ui_control(u, control);
    }
    if (u->opening && (int32_t)(ms - u->opens) >= 0)
        ui_opening(u);
    if (u->redraw) {
        struct kz_surface out = { UI_DRAWN, STRIP, W, KZ_STRIP_H, W };
        u->redraw = false;
        kz_draw_strip(&u->strip, &out, &u->menu, UI_PICTURES);
        for (int i = 0; i < u->strip.count; i++)
            ui_show(u, u->strip.dirty[i], u->menu.mode != KZ_SHOOTING);
    }
    return false;
}

/* Put Fuji's pixels back. Returns pixels that differ. */
static uint32_t ui_stop(struct ui *u)
{
    uint32_t wrong = 0;
    for (int i = 0; i < STRIP; i++) {
        u->panel[i] = UI_SAVED[i];
        if (i % W == 0) tick(u->clock);
    }
    for (int i = 0; i < STRIP; i++) wrong += u->panel[i] != UI_SAVED[i];
    tick(u->clock);
    u->panel = 0;
    return wrong;
}
