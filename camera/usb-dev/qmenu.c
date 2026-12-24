/* The Kaizen Q menu on a paused X-E2 4.11: reads the dial and buttons from their pins,
 * draws the strip over the frozen screen, then restores Fuji's pixels and lets it resume.
 * Q opens and closes, the dial selects, pressing the dial confirms. The shutter button,
 * the Fn2 (trash) button or `idle_ms` without input ends it. RAM only; no setting changes. */
#include "../strip.c"
#include "../menu.c"

typedef uint8_t u8;
typedef uint32_t u32;
enum { W = 720, H = 480, STRIP_Y = H - KZ_STRIP_H, STRIP = W * KZ_STRIP_H, LOG = 240 };

struct job {
    u32 magic, idle_ms, total_ms, counts_per_ms;    /* in */
    u32 result, end, elapsed_ms, steps, presses;    /* out */
    u32 selected, committed, open_ms, worst_step_us, unrestored, events;
    u32 log[LOG];                                   /* time in ms << 8 | kind << 4 | value */
};
enum { END_IDLE = 1, END_LIMIT, END_SHUTTER, END_FN2 };
enum { SEEN_DIAL, SEEN_STEP, SEEN_BUTTON };

#define REG(a) (*(volatile u32 *)(a))
#define PORT(n) REG(0xfff89014u + (n) * 0x40u)
#define TIMER REG(0xfff91000u)
#define PERIOD REG(0xfff91004u)
#define FRAME_POINTER REG(0x40c7c1f4u)
#define ROOM ((u32 *)0x400000)      /* RAM that stock never loads or touches */

void *memcpy(void *to, const void *from, size_t n)
{
    u8 *d = to; const u8 *s = from;
    while (n--) *d++ = *s++;
    return to;
}
void *memset(void *to, int v, size_t n)
{
    u8 *d = to;
    while (n--) *d++ = (u8)v;
    return to;
}
void __aeabi_memclr(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memclr4(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memclr8(void *to, size_t n) { memset(to, 0, n); }

/* Milliseconds from Fuji's free-running tick timer. It counts up on the camera and down in
 * the emulator, so the direction is measured first.
 * Call at least once per period; a longer gap only makes the clock run slow. */
struct clock { u32 last, part, ms, per_ms, period; bool down; };

static u32 tick(struct clock *c)
{
    u32 now = TIMER;
    u32 from = c->down ? now : c->last, to = c->down ? c->last : now;
    c->part += to >= from ? to - from : to + c->period - from;
    c->last = now;
    while (c->part >= c->per_ms) {
        c->part -= c->per_ms;
        c->ms++;
    }
    return c->ms;
}

static struct clock start_clock(u32 per_ms)
{
    int falls = 0;
    u32 last = TIMER;
    for (int i = 0; i < 64; i++) {      /* a reload can flip one of these, never most */
        u32 now = TIMER;
        falls += now < last ? 1 : now > last ? -1 : 0;
        last = now;
    }
    return (struct clock){ last, 0, 0, per_ms, PERIOD, falls > 0 };
}

struct screen { volatile u32 *panel; u32 *strip, *saved; };

/* Kaizen draws 0xAABBGGRR; the panel takes 0xRRGGBBAA. */
static void show(struct screen *s, struct kz_rect r, bool open, struct clock *c)
{
    for (int y = r.y; y < r.y + r.h; y++) {
        for (int x = r.x; x < r.x + r.w; x++)
            s->panel[y * W + x] = open ? __builtin_bswap32(s->strip[y * W + x]) : s->saved[y * W + x];
        tick(c);
    }
}

static void pictures(struct kz_thumbnails *t)
{
    static const u32 tint[KZ_RECIPE_COUNT] = { 0xffd09040, 0xff508090, 0xff30a0f0, 0xff40b040,
                                               0xffd0b0f0, 0xffb0b0b0, 0xff3070c0 };
    for (int i = 0; i < KZ_RECIPE_COUNT; i++)
        for (int y = 0; y < KZ_THUMB_H; y++)
            for (int x = 0; x < KZ_THUMB_W; x++) {
                int hill = y > 40 + ((x * (i + 3)) & 31) / 2;
                t->slot[i][y * KZ_THUMB_W + x] = 0xff000000 | (hill ? (tint[i] >> 1) & 0x7f7f7f : tint[i] & 0xffffff);
            }
}

static void note(struct job *j, u32 ms, u32 kind, u32 value)
{
    if (j->events < LOG)
        j->log[j->events] = ms << 8 | kind << 4 | value;
    j->events++;
}

/* Bits: 0 Q, 1 dial press, 2 shutter half, 3 shutter full, 4 Fn2. Pins read low when pressed. */
static u32 buttons(void)
{
    u32 zero = ~PORT(0), two = ~PORT(2), four = ~PORT(4);
    return (four >> 5 & 1) | (zero >> 10 & 1) << 1 | (zero >> 2 & 1) << 2 | (zero >> 3 & 1) << 3 |
           (two >> 9 & 1) << 4;
}

/* Quarter turns of the two-wire dial, indexed by previous phase * 4 + phase. */
static const signed char quarter[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };

static u32 session(struct job *j, struct screen *s, struct kz_thumbnails *pics)
{
    struct clock c = start_clock(j->counts_per_ms);
    struct kz_surface out = { s->strip, STRIP, W, KZ_STRIP_H, W };
    struct kz_menu menu = { 0 };
    struct kz_strip state = { 0 };
    u32 held = buttons(), candidate = held, since = 0, quiet = 0, phase = PORT(3) >> 8 & 3, end = 0;
    int turned = 0;
    bool redraw = true;

    kz_menu_press(&menu, KZ_QUICK_MENU);
    for (;;) {
        u32 ms = tick(&c), now, next = PORT(3) >> 8 & 3;
        enum kz_control control = KZ_UNMAPPED;

        if (next != phase) {
            note(j, ms, SEEN_DIAL, next);
            turned += quarter[phase << 2 | next];
            phase = next;
            quiet = ms;
            if (phase == 3) {       /* both wires high: at rest in a click */
                if (turned >= 2 || turned <= -2) {
                    control = turned > 0 ? KZ_DIAL_RIGHT : KZ_DIAL_LEFT;
                    j->steps++;
                    note(j, ms, SEEN_STEP, turned > 0);
                }
                turned = 0;
            }
        }
        now = buttons();
        if (now != candidate) {
            candidate = now;
            since = ms;
        } else if (now != held && ms - since >= 8) {    /* steady for 8 ms */
            u32 pressed = now & ~held;
            held = now;
            quiet = ms;
            note(j, ms, SEEN_BUTTON, now & 15);
            if (pressed) j->presses++;
            if (pressed & 12) end = END_SHUTTER;
            else if (pressed & 16) end = END_FN2;
            else if (pressed & 1) control = KZ_QUICK_MENU;
            else if (pressed & 2) control = KZ_DIAL_PRESS;
        }
        if (ms - quiet >= j->idle_ms) end = END_IDLE;
        if (ms >= j->total_ms) end = END_LIMIT;
        if (end) break;

        if (control != KZ_UNMAPPED) {
            u32 token;
            kz_menu_press(&menu, control);
            while ((token = kz_menu_request(&menu)))
                kz_menu_complete(&menu, token, true);   /* nothing to apply yet */
            redraw = true;
        }
        if (redraw) {
            u32 began = c.ms * 1000 + 0, part = c.part;
            bool open = menu.mode != KZ_SHOOTING, first = !state.valid;
            kz_draw_strip(&state, &out, &menu, pics);
            tick(&c);
            for (int i = 0; i < state.count; i++)
                show(s, state.dirty[i], open, &c);
            redraw = false;
            if (first)
                j->open_ms = c.ms - began / 1000;
            else if (state.dirty[0].h != KZ_STRIP_H) {
                u32 counts = (c.ms - began / 1000) * c.per_ms + c.part - part;
                if (counts > j->worst_step_us) j->worst_step_us = counts;   /* counts; host converts */
            }
        }
    }
    while (buttons() && c.ms - quiet < 3000)    /* let go before Fuji looks again */
        tick(&c);
    j->selected = menu.selected;
    j->committed = menu.committed;
    j->elapsed_ms = c.ms;
    return end;
}

__attribute__((section(".text.entry"))) unsigned char kaizen_main(struct job *j)
{
    u32 cpsr, i, frame = FRAME_POINTER & 0x3fffffff;
    struct kz_thumbnails *pics = (struct kz_thumbnails *)(ROOM + 2 * STRIP);
    struct screen s = { (volatile u32 *)(frame | 0x40000000) + STRIP_Y * W, ROOM, ROOM + STRIP };
    _Static_assert(2 * STRIP * 4 + sizeof *pics <= 0x240000, "must fit the unused RAM");

    j->result = 1;
    if (j->magic != 0x4b5a514d || frame < 0x2000000 || frame > 0x4000000 || !j->counts_per_ms || !PERIOD)
        return 0;
    pictures(pics);
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
    __asm__ volatile("cpsid i" ::: "memory");
    for (i = 0; i < STRIP; i++)
        s.saved[i] = s.panel[i];
    j->end = session(j, &s, pics);
    for (i = 0; i < STRIP; i++)
        s.panel[i] = s.saved[i];
    for (i = 0; i < STRIP; i++)
        j->unrestored += s.panel[i] != s.saved[i];
    if (!(cpsr & 0x80))
        __asm__ volatile("cpsie i" ::: "memory");
    j->result = 0;
    return 0;
}
