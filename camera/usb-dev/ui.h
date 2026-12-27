/* Kaizen's screen on an X-E2 4.11 that Kaizen holds: the live picture with one line of values, and
 * the Q menu. The buttons and dials are read from their pins. Fuji's icons go away and come back on
 * leaving. In Q the dial tries a choice, up and down change the row, OK or a dial press keeps it and
 * BACK undoes it. */
#include "../strip.c"
#include "../menu.c"
#include "look.h"
#include "balance.h"

enum { W = 720, H = 480, STRIP_Y = H - KZ_STRIP_H, STRIP = W * KZ_STRIP_H, SCREEN = W * H };
#define PORT(n) REG(0xfff89014u + (n) * 0x40u)
#define VOLTAGE(n) REG(0xfff8a030u + (n) * 4)  /* the converter runs by itself: 0 to 1023 */
#define FRAME_POINTER REG(0x40c7c1f4u)
#define SPEED_RANGES ((const volatile uint16_t (*)[2])0x4206b700u)          /* of this camera: highest, */
#define COMPENSATION_RANGES ((const volatile uint16_t (*)[2])0x4206b740u)   /* lowest voltage per place */
#define FUJI_ISO REG(0x40cbf18cu)
#define FUJI_TIMER REG(0x40cbf268u)
#define FUJI_DRIVE REG(0x40cbf114u)         /* 1: continuous, others are kinds of brackets */
#define ROOM ((uint32_t *)0x400000)         /* RAM that stock never loads or touches */

struct ui {
    struct clock *clock;
    struct kz_menu menu;
#ifdef KZ_XE2_EMULATOR
    struct kz_views views;
    uint8_t files;
    int8_t brightness;
    bool scan;
#ifdef KZ_PRISM
    bool prism_off;
#endif
#endif
    struct kz_strip strip;
    struct look_state look;
    struct kz_dials dials, turning;         /* the top dials: shown, last seen and from when */
    uint32_t turned_at;
    uint8_t iso, drive;                     /* as Fuji had them */
    uint32_t opens;                         /* when the menu can open, if it is opening */
    int row;                                /* of the small pictures, 0 before the scene is taken */
    bool opening;
    volatile uint32_t *panel;
    uint32_t held, candidate, since;        /* buttons: accepted, last seen and from when */
    uint32_t phase, steps, presses;
    int turned, clicks;                     /* quarter turns so far; whole clicks not yet handled */
    enum kz_control remote;                 /* one press from the host */
    bool redraw;
    bool shutter;                           /* it was the shutter that ended this */
};
#define UI_DRAWN ROOM
#define UI_SAVED (ROOM + STRIP)
#define UI_PICTURES ((struct kz_thumbnails *)(ROOM + STRIP + SCREEN))
_Static_assert(0x400000 + (STRIP + SCREEN) * 4 + sizeof(struct kz_thumbnails) <= 0x5da000, "look.h is next");

/* Bits: 0 Q, 1 dial press, 2 shutter half, 3 shutter full, 4 Fn2, 5 MENU/OK, 6 DISP/BACK, 7 up,
 * 8 down. Pins read low when pressed. The last four share two voltages with AE-L, AF-L, left and
 * right; the ranges are Fuji's. */
static uint32_t ui_buttons(void)
{
    uint32_t zero = ~PORT(0), two = ~PORT(2), four = ~PORT(4), shared = VOLTAGE(9), selector = VOLTAGE(8);
#ifdef KZ_XE2_EMULATOR
    uint32_t play = VOLTAGE(6);
    uint32_t extra = (play >= 881 && play <= 905) || (play >= 619 && play <= 675) ||
                     (play >= 268 && play <= 325);
#else
    uint32_t extra = 0;
#endif
    return extra << 9 | (four >> 5 & 1) | (zero >> 10 & 1) << 1 | (zero >> 2 & 1) << 2 | (zero >> 3 & 1) << 3 |
           (two >> 9 & 1) << 4 | (uint32_t)(shared < 256) << 5 |
           (uint32_t)(shared >= 597 && shared < 725) << 6 |
           (uint32_t)(selector < 256) << 7 | (uint32_t)(selector >= 256 && selector < 597) << 8;
}

static int ui_place(const volatile uint16_t (*ranges)[2], int places, uint32_t voltage)
{
    for (int i = 0; i < places; i++)
        if (voltage <= ranges[i][0] && voltage >= ranges[i][1]) return i;
    return -1;
}

/* The shutter speed and compensation dials. Between two places the last one counts. */
static struct kz_dials ui_top(struct kz_dials was)
{
    int speed = ui_place(SPEED_RANGES, KZ_SPEED_A, VOLTAGE(3));
    int compensation = ui_place(COMPENSATION_RANGES, 19, VOLTAGE(4));
    if (speed >= 0) was.speed = speed + 1;
    if (compensation >= 0) was.compensation = compensation - 9;
    return was;
}

/* How many stops less light than the ISO says the sensor gets, for the look's dynamic range. A
 * chosen ISO can be too low for all of that, and then it is less. Fuji has the same rule. */
static unsigned ui_stops(const uint8_t choice[KZ_ROWS])
{
    unsigned stops = looks[choice[KZ_LOOK]].stops, iso = choice[KZ_ISO];
    return iso && iso - 1 < stops ? iso - 1 : stops;
}

/* What the photo can get with these dials and this ISO: one amount of light when neither is
 * automatic. Auto goes as far as the look says. The aperture is in the live picture already. */
static void ui_light(const struct ui *u, uint32_t *least, uint32_t *most)
{
    static const uint8_t halves[KZ_SPEED_COUNT] = {     /* the time is 2 ^ -(halves / 2) s; 0: not known */
        [KZ_SPEED_4] = 4, [KZ_SPEED_8] = 6, [KZ_SPEED_15] = 8, [KZ_SPEED_30] = 10, [KZ_SPEED_60] = 12,
        [KZ_SPEED_125] = 14, [KZ_SPEED_180] = 15, [KZ_SPEED_250] = 16, [KZ_SPEED_500] = 18,
        [KZ_SPEED_1000] = 20, [KZ_SPEED_2000] = 22, [KZ_SPEED_4000] = 24 };
    const uint8_t *range = looks[u->menu.selected[KZ_LOOK]].iso;
    int time = halves[u->dials.speed], iso = u->menu.selected[KZ_ISO], fastest = time ? time : 24;
    uint32_t light = (fastest & 1 ? LIGHT_SECOND * 181 / 128 : LIGHT_SECOND) >> ((fastest + 1) / 2);
    *least = light << (iso ? iso - 1 : range[0]);
    *most = time ? light << (iso ? iso - 1 : range[1]) : LIGHT_ANY;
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
static bool ui_start(struct ui *u, struct clock *c, unsigned look)
{
    uint32_t frame = FRAME_POINTER & 0x3fffffff;
    if (frame < 0x2000000 || frame > 0x4000000)
        return false;
    /* Fuji's list: Auto with six limits, then thirds of a stop from 64 to 6400 and more. */
    static const uint8_t isos[26] = { 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5,
                                       5, 6, 6 };
    uint32_t iso = FUJI_ISO, timer = FUJI_TIMER, drive = FUJI_DRIVE == 1 ? KZ_BURST : KZ_ONE;
    *u = (struct ui){ .clock = c, .panel = (volatile uint32_t *)(frame | 0x40000000),
                      .phase = PORT(3) >> 8 & 3, .remote = KZ_UNMAPPED, .redraw = true };
    u->held = u->candidate = ui_buttons();
    u->dials = u->turning = ui_top(u->dials);
    u->iso = u->menu.committed[KZ_ISO] = u->menu.selected[KZ_ISO] = iso < sizeof isos ? isos[iso] : KZ_ISO_COUNT - 1;
    u->drive = u->menu.committed[KZ_DRIVE] = u->menu.selected[KZ_DRIVE] = (uint8_t)(timer == 1 ? KZ_IN_10_S : timer == 2 ? KZ_IN_2_S : drive);
#ifdef KZ_XE2_EMULATOR
    uint32_t files = REG(0x40cbf170u);
    u->files = u->views.kept.files = files <= 2 ? files : 0;
    // X-E2 UI_SETP_LCD_BRIGHTNESS stores its menu key in the low nibble.
    int lcd = (*(volatile uint8_t *)0x40cb6906u & 15) - 5;
    u->brightness = u->views.kept.brightness = lcd < -2 ? -2 : lcd > 2 ? 2 : lcd;
#endif
    look_start(&u->look);
    if (u->look.on && look) {
        u->menu.committed[KZ_LOOK] = u->menu.selected[KZ_LOOK] = u->menu.applied = u->menu.target = (uint8_t)look;
        look_show(&u->look, look);
    }
    balance_start(&u->look);
    volatile uint32_t *panel = u->panel;
    uint32_t *saved = UI_SAVED;
    for (int y = 0; y < SCREEN / W; y++, tick(c))
        for (int left = W; left; left--, panel++) {
            *saved++ = *panel;
            if (y < STRIP_Y) *panel = 0;        /* only the picture */
        }
    return true;
}

/* Kaizen draws 0xAABBGGRR; the panel takes 0xRRGGBBAA. Keeps an eye on the dial and
 * the clock meanwhile. */
static void ui_show(struct ui *u, struct kz_rect r)
{
    for (int y = r.y; y < r.y + r.h; y++) {
        volatile uint32_t *to = u->panel + (STRIP_Y + y) * W + r.x;
        const uint32_t *from = UI_DRAWN + y * W + r.x;
        for (int left = r.w; left; left--) *to++ = __builtin_bswap32(*from++);
        ui_dial(u);
        tick(u->clock);
    }
}

#ifdef KZ_XE2_EMULATOR
static void fuji_delay(uint32_t ticks);
static void ui_draw(struct ui *u);
#ifdef KZ_XE2_COLD      /* ../experiment/finder.h */
static bool finder_on(void), finder_moves(void), finder_photo(const struct ui *u, bool detail), finder_off(struct clock *c), finder_shows(void);
static void finder_place(const struct ui *u), finder_waits(void), finder_forgets(void), finder_dark(struct ui *u);
static void finder_frame(const struct ui *u);
static bool lens_busy(void);        /* ../experiment/lens.h */
static void lens_leaves(struct ui *u);
struct kz_glass;
static void lens_tells(struct kz_glass *to);
#else                   /* Fuji's software looks after the viewfinder, and Kaizen has the LCD */
static bool finder_on(void) { return false; }
static bool lens_busy(void) { return false; }
static bool finder_moves(void) { return false; }
static bool finder_shows(void) { return true; }
static bool finder_photo(const struct ui *u, bool detail) { return !u && detail; }
static bool finder_off(struct clock *c) { return !c; }
static void finder_place(const struct ui *u) { (void)u; }
static void finder_waits(void) {}
static void finder_forgets(void) {}
static void finder_dark(struct ui *u) { (void)u; }
#endif
#include "../experiment/develop.h"
#include "../experiment/store.h"
#include "../experiment/playback.h"
#include "../experiment/still.h"
#include "../experiment/power.h"
#endif

static void ui_control(struct ui *u, enum kz_control control)
{
    uint32_t token;
#ifdef KZ_PRISM
    if (control == KZ_DIAL_PRESS && !u->opening && u->views.view == KZ_LIVE && u->menu.mode == KZ_SHOOTING) {
        u->prism_off = !u->prism_off;
        return;
    }
#endif
#ifdef KZ_XE2_EMULATOR
    if (!u->opening && playback_key(u, control)) return;
#endif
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
        if (u->look.shown != u->menu.committed[KZ_LOOK])
            look_show(&u->look, u->menu.committed[KZ_LOOK]);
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
static void ui_draw(struct ui *u)
{
    struct kz_surface out = { UI_DRAWN, STRIP, W, KZ_STRIP_H, W };
    u->redraw = false;
#ifdef KZ_XE2_EMULATOR
    u->strip.notice = still.notice;
    u->strip.saving = (uint8_t)still.waiting;
    u->strip.seconds = still.seconds;
#endif
#ifdef KZ_XE2_COLD
    finder_frame(u);
#endif
    kz_draw_strip(&u->strip, &out, &u->menu, &u->dials, UI_PICTURES);
    for (int i = 0; i < u->strip.count; i++)
        ui_show(u, u->strip.dirty[i]);
}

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
#ifdef KZ_XE2_EMULATOR
        if (pressed) still_notice(u, KZ_NO_NOTICE);
#endif
        if (pressed & 0x1c) {
            u->shutter = pressed & 0x0c;
            return true;
        }
        if (pressed & 0x200) ui_control(u, KZ_PLAY);
        else if (pressed & 1) ui_control(u, KZ_QUICK_MENU);
        else if (pressed & 2) ui_control(u, KZ_DIAL_PRESS);
        else if (pressed & 0x20) ui_control(u, KZ_MENU_OK);
        else if (pressed & 0x40) ui_control(u, KZ_DISP_BACK);
        else if (pressed & 0x80) ui_control(u, KZ_UP);
        else if (pressed & 0x100) ui_control(u, KZ_DOWN);
    }
    struct kz_dials top = ui_top(u->turning);
    if (top.speed != u->turning.speed || top.compensation != u->turning.compensation) {
        u->turning = top;
        u->turned_at = ms;
    } else if ((top.speed != u->dials.speed || top.compensation != u->dials.compensation) &&
               ms - u->turned_at >= 60) {
        u->dials = top;
        u->redraw = true;
    }
    if (u->remote != KZ_UNMAPPED) {
        enum kz_control control = u->remote;
        u->remote = KZ_UNMAPPED;
        if (control == KZ_SHUTTER_HALF) return u->shutter = true;
        ui_control(u, control);
    }
    if (u->opening && (int32_t)(ms - u->opens) >= 0)
        ui_opening(u);
#ifdef KZ_XE2_EMULATOR
    if (u->views.view != KZ_LIVE) return false;
#endif
    if (u->redraw) ui_draw(u);
    return false;
}

/* Put Fuji's pixels back. Returns how many of a sample differ. */
static uint32_t ui_stop(struct ui *u)
{
    uint32_t wrong = 0;
    volatile uint32_t *panel = u->panel;
    const uint32_t *saved = UI_SAVED;
    for (int y = 0; y < SCREEN / W; y++, tick(u->clock))
        for (int left = W; left; left--) *panel++ = *saved++;
    for (int i = 0; i < SCREEN; i += 17) wrong += u->panel[i] != UI_SAVED[i];   /* reading it is slow */
    tick(u->clock);
    u->panel = 0;
    return wrong;
}
