/* Draw a Kaizen test card with the real Q strip on the X-E2 4.11 screen, hold it, put
 * Fuji's pixels back. With `pause` set, interrupts stay off on this core while it shows,
 * so none of Fuji's tasks run here. RAM only. */
#include "../strip.c"

typedef uint8_t u8;
typedef uint32_t u32;
enum { W = 720, H = 480, STRIP_Y = H - KZ_STRIP_H };

struct job {
    u32 magic, pause, spins, selected;      /* in */
    u32 result, frame, changed, cpsr;       /* out: changed = strip pixels something else drew over */
    u32 unrestored, frame_after;            /* pixels that did not go back; buffer shown at the end */
};

/* 0x390000-0x640000 is RAM that stock never loads or touches. */
#define ROOM ((u32 *)0x400000)
#define FRAME_POINTER (*(volatile u32 *)0x40c7c1f4)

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

void __aeabi_memclr8(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memclr4(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memclr(void *to, size_t n) { memset(to, 0, n); }

/* Kaizen draws 0xAABBGGRR; the panel takes 0xRRGGBBAA. */
static u32 panel(u32 c) { return __builtin_bswap32(c); }

static void fill(volatile u32 *f, int x, int y, int w, int h, u32 color)
{
    for (int r = y; r < y + h; r++)
        for (int c = x; c < x + w; c++)
            f[r * W + c] = panel(color);
}

static void words(volatile u32 *f, int x, int y, const char *s, int scale, u32 color)
{
    for (; *s; s++, x += 6 * scale)
        if (*s == '-')      /* the strip font has no hyphen */
            fill(f, x + scale, y + 3 * scale, 3 * scale, scale, color);
        else for (int r = 0; r < 7; r++)
            for (int c = 0; c < 5; c++)
                if (glyphs[*s - ' '][r] & (16 >> c))
                    fill(f, x + c * scale, y + r * scale, scale, scale, color);
}

static void card(volatile u32 *f)
{
    static const u32 bars[8] = { 0xffffffff, 0xff00ffff, 0xffffff00, 0xff00ff00,
                                 0xffff00ff, 0xff0000ff, 0xffff0000, 0xff000000 };
    fill(f, 0, 0, W, H, 0xff1c1814);
    for (int i = 0; i < 8; i++)
        fill(f, i * (W / 8), 0, W / 8, 56, bars[i]);
    words(f, 126, 96, "KAIZEN", 13, GOLD);
    words(f, 138, 220, "RUNNING ON X-E2", 5, WHITE);
    fill(f, 0, 0, W, 4, WHITE);
    fill(f, 0, H - 4, W, 4, WHITE);
}

static void pictures(struct kz_thumbnails *t)
{
    static const u32 tint[KZ_RECIPE_COUNT] = { 0xffd09040, 0xff508090, 0xff30a0f0, 0xff40b040,
                                               0xffd0b0f0, 0xffb0b0b0, 0xff3070c0 };
    for (int i = 0; i < KZ_RECIPE_COUNT; i++)
        for (int y = 0; y < KZ_THUMB_H; y++)
            for (int x = 0; x < KZ_THUMB_W; x++) {
                int hill = y > 40 + ((x * (i + 3)) & 31) / 2, shade = hill ? 1 : 0;
                t->slot[i][y * KZ_THUMB_W + x] = 0xff000000 | ((tint[i] >> shade) & (shade ? 0x7f7f7f : 0xffffff));
            }
}

__attribute__((section(".text.entry"))) unsigned char kaizen_main(struct job *j)
{
    enum { SAVED = W * H, STRIP = W * KZ_STRIP_H };
    _Static_assert((SAVED + STRIP) * 4 + sizeof(struct kz_thumbnails) <= 0x240000, "must fit the unused RAM");
    u32 *room = ROOM, cpsr, i, frame = FRAME_POINTER & 0x3fffffff;
    volatile u32 *f = (volatile u32 *)(frame | 0x40000000);
    j->result = 1;
    j->frame = frame;
    if (j->magic != 0x4b5a5343 || frame < 0x2000000 || frame > 0x4000000 || j->selected >= KZ_RECIPE_COUNT)
        return 0;
    {
        u32 *strip = room + SAVED;
        struct kz_thumbnails *t = (struct kz_thumbnails *)(strip + STRIP);
        struct kz_menu menu = { 0 };
        struct kz_strip state = { 0 };
        struct kz_surface out = { strip, STRIP, W, KZ_STRIP_H, W };
        menu.selected = (uint8_t)j->selected;
        menu.mode = KZ_BROWSING;
        pictures(t);
        if (!kz_draw_strip(&state, &out, &menu, t)) {
            j->result = 2;
            return 0;
        }
        __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
        j->cpsr = cpsr;
        if (j->pause)
            __asm__ volatile("cpsid i" ::: "memory");
        for (i = 0; i < SAVED; i++)
            room[i] = f[i];
        card(f);
        for (i = 0; i < STRIP; i++)
            f[STRIP_Y * W + i] = panel(strip[i] | 0xff000000);
        for (i = j->spins; i; i--)
            __asm__ volatile("nop");
        j->changed = 0;
        for (i = 0; i < STRIP; i++)
            j->changed += f[STRIP_Y * W + i] != panel(strip[i] | 0xff000000);
        for (i = 0; i < SAVED; i++)
            f[i] = room[i];
        j->unrestored = 0;
        for (i = 0; i < SAVED; i++)
            j->unrestored += f[i] != room[i];
        j->frame_after = FRAME_POINTER & 0x3fffffff;
        if (j->pause && !(cpsr & 0x80))
            __asm__ volatile("cpsie i" ::: "memory");
    }
    j->result = 0;
    return 0;
}
