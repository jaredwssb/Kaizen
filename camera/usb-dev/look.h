/* The look of the live picture on an X-E2 4.11 that Kaizen holds. The hardware colors each frame by
 * the values in one block of registers, so a look is one set of writes. Fuji keeps a copy of all of
 * them in RAM; it goes back on leaving. The block is only written, as Fuji does. */
#include "../xe2/color.h"

#define LOOK_REGISTER(o) REG(0xfff19000u + (o))
#define FUJI_LOOK_AT 0x1545398u
#define FUJI_LOOK(o) (((const volatile uint32_t *)FUJI_LOOK_AT)[(o) / 4])
#define FUJI_HOLDS_LOOK REG(0x1545564u)         /* not 0 while live view keeps the block running */
#define LOOK_CURVES ((uint8_t (*)[1024])0x5da000)       /* free RAM past the menu's */
#define LOOK_POINTS ((uint32_t (*)[KZ_THUMB_W])0x5dc000)

enum { LOOK_COUNT = sizeof looks / sizeof *looks, LOOK_SHOWS = 45 /* ms until the whole picture has it */ };
_Static_assert(LOOK_COUNT == KZ_RECIPE_COUNT, "one look for each recipe");

/* Register, place in Fuji's copy and count of everything a look sets, with what is the same in all:
 * the gain after the sensor's (1024 is 1), the curve's segments and color by level (254 is 1). Light
 * by level depends on the dynamic range alone. Fuji's first gain goes down to a quarter, for the exposure Fuji has then. */
static const uint16_t look_places[][3] = {
    { 0x12c, 0x38, 1 },
    { 0x200, 0x3c, 2 }, { 0x304, 0x54, 11 }, { 0x400, 0x80, 6 }, { 0x500, 0x98, 2 },
    { 0x508, 0xa0, 14 }, { 0x604, 0xe0, 2 }, { 0x640, 0x11c, 6 },
};

struct look_state {
    const volatile uint8_t *picture;            /* 720x480, bytes Y Y Cb Cr */
    uint32_t red, green, blue;                  /* Fuji's white balance */
    uint16_t level[256];                        /* light, 0 to 4095, behind each level of a point */
    uint8_t shown, taken;                       /* looks: on the picture, and when the points were */
    uint32_t lift[LOOK_LIFT];                   /* light by level */
    bool on;
};

/* The picture shows so much more light than the sensor gets, 512 to 2048 for 1 to 4 times, which
 * leaves room for highlights. Between two of look_lifts it is a mix of them. */
static void look_range(struct look_state *l, uint32_t times)
{
    int stops = times > 1024, part = (int)(times - (512u << stops)) >> (6 + stops);    /* eighths */
    for (int i = 0; i < LOOK_LIFT; i++) {
        uint32_t a = look_lifts[stops][i], b = look_lifts[stops + 1][i], both = 0;
        for (int half = 0; half < 32; half += 16)
            both |= ((a >> half & 0x1fff) * (uint32_t)(8 - part) + (b >> half & 0x1fff) * (uint32_t)part) >> 3 << half;
        LOOK_REGISTER(0x304 + 4 * i) = l->lift[i] = both;
    }
    barrier();
}

static void look_white(const struct look_state *l, const struct look *k)
{
    uint32_t red = l->red * k->warm[0] >> 8, blue = l->blue * k->warm[1] >> 8;
    LOOK_REGISTER(0x200) = (red > 0x7fff ? 0x7fff : red) | l->green << 16;
    LOOK_REGISTER(0x204) = blue > 0x7fff ? 0x7fff : blue;
}

static void look_show(struct look_state *l, unsigned slot)
{
    const struct look *k = &looks[slot];
    const uint32_t *w = k->words;
    LOOK_REGISTER(0x12c) = 1024;
    look_white(l, k);
    for (int i = 0; i < LOOK_MATRIX; i++) LOOK_REGISTER(0x400 + 4 * i) = *w++;
    LOOK_REGISTER(0x500) = 0x65554322;
    LOOK_REGISTER(0x504) = 6;
    for (int i = 0; i < LOOK_CURVE; i++) LOOK_REGISTER(0x508 + 4 * i) = *w++;
    for (int i = 0; i < LOOK_CHROMA; i++) LOOK_REGISTER(0x604 + 4 * i) = *w++;
    LOOK_REGISTER(0x640) = 0xe6c87840;
    for (int i = 0; i < 5; i++) LOOK_REGISTER(0x644 + 4 * i) = 254 << 16;
    barrier();
    l->shown = slot;
}

/* With Fuji paused. Stays off if anything is not as expected. */
static void look_start(struct look_state *l)
{
    uint32_t picture = REG(0x40c7c180u) & 0x3ffffff0, wb = FUJI_LOOK(0x3c);
    *l = (struct look_state){ .picture = (const volatile uint8_t *)(picture | 0x40000000u),
                              .red = wb & 0x7fff, .green = wb >> 16, .blue = FUJI_LOOK(0x40) & 0x7fff };
    if (picture < 0x2000000 || picture >= 0x10000000 || !FUJI_HOLDS_LOOK || l->red < 64 || l->green < 64 ||
        l->blue < 64 || l->green > 0x7fff || FUJI_LOOK(0x98) != 0x65554322 || FUJI_LOOK(0x9c) != 6)
        return;
    for (int i = 0; i < LOOK_COUNT; i++) look_curve(&looks[i], LOOK_CURVES[i]);
    l->on = true;
    look_range(l, 512);
    look_show(l, 0);
}

static void look_stop(struct look_state *l)
{
    if (!l->on)
        return;
    l->on = false;
    for (unsigned p = 0; p < sizeof look_places / sizeof *look_places; p++)
        for (int i = 0; i < look_places[p][2]; i++)
            LOOK_REGISTER(look_places[p][0] + 4 * i) = FUJI_LOOK(look_places[p][1] + 4 * i);
    barrier();
}

static bool look_reversible(const struct look_state *l) { return l->on && looks[l->shown].back[0]; }

/* The light, 0 to 4095, behind each level of a picture with this curve. */
static void look_levels(const uint8_t *curve, uint16_t *level)
{
    for (int v = 0, at = 0; v < 256; v++) {
        while (at < 1023 && curve[at] < v) at++;
        level[v] = (uint16_t)(4 * at + 2);
    }
}

/* What undoes a look's color, then the white-balanced light behind a point: Y Y Cb Cr. False if the
 * curve ends there, so that it can have been more. */
static void look_color(const struct look *k, int *color)
{
    color[0] = (int)divide(1436u << 10, k->words[LOOK_WORDS - 2] & 0x1fff);     /* 1.402 and 1.772 over the look's */
    color[1] = (int)divide(1815u << 10, k->words[LOOK_WORDS - 1] & 0x1fff);
}
static bool look_undo(const struct look *k, const int *color, const uint16_t *level, const uint8_t *p, int *scene)
{
    int luma = p[0], red = (p[3] - 128) * color[0] >> 10, blue = (p[2] - 128) * color[1] >> 10;
    int green = luma - ((521 * red + 199 * blue) >> 10), light[3];
    light[0] = level[look_byte(luma + red)];
    light[1] = level[look_byte(green)];
    light[2] = level[look_byte(luma + blue)];
    for (int i = 0; i < 3; i++) scene[i] = look_part(k->back + 3 * i, light);
    return luma + red < 250 && green < 250 && luma + blue < 250;
}

/* Take a point of the live picture for each pixel of a small one, a tenth of its size. A pair of
 * pixels is 4 bytes. Needs look_reversible. */
static void look_take(struct look_state *l)
{
    for (int y = 0; y < KZ_THUMB_H; y++) {
        const volatile uint32_t *row = (const volatile uint32_t *)(l->picture + (y * 10 + 5) * 1440);
        for (int x = 0; x < KZ_THUMB_W; x++) LOOK_POINTS[y][x] = row[x * 5 + 2];
    }
    look_levels(LOOK_CURVES[l->shown], l->level);
    l->taken = l->shown;
}

/* One row of the small pictures in every look: undo the look the points had, then do each of them. */
static void look_row(const struct look_state *l, struct kz_thumbnails *t, int y)
{
    const struct look *then = &looks[l->taken];
    int color[2], scene[3];
    look_color(then, color);
    for (int x = 0; x < KZ_THUMB_W; x++) {
        look_undo(then, color, l->level, (const uint8_t *)&LOOK_POINTS[y][x], scene);
        for (int i = 0; i < LOOK_COUNT; i++) {
            t->slot[i][y * KZ_THUMB_W + x] = look_pixel(&looks[i], LOOK_CURVES[i], scene);
        }
    }
}
