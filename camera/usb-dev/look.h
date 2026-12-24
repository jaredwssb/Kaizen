/* The look of the live picture on an X-E2 4.11 that Kaizen holds. The hardware colors each frame by
 * the values in one block of registers, so a look is one set of writes. Fuji keeps a copy of all of
 * them in RAM; it goes back on leaving. The block is only written, as Fuji does. */
#include "../xe2/looks.h"

#define LOOK_REGISTER(o) REG(0xfff19000u + (o))
#define FUJI_LOOK(o) (((const volatile uint32_t *)0x1545398u)[(o) / 4])
#define FUJI_HOLDS_LOOK REG(0x1545564u)         /* not 0 while live view keeps the block running */
#define LOOK_CURVES ((uint8_t (*)[1024])0x540000)       /* free RAM past the menu's */
#define LOOK_POINTS ((uint32_t (*)[KZ_THUMB_W])0x542000)

enum { LOOK_COUNT = sizeof looks / sizeof *looks, LOOK_SHOWS = 45 /* ms until the whole picture has it */ };
_Static_assert(LOOK_COUNT == KZ_RECIPE_COUNT, "one look for each recipe");

/* Register, place in Fuji's copy and count of everything a look sets, with what is the same in all:
 * light by level (512 is 1), the curve's segments and color by level (254 is 1). */
static const uint16_t look_places[][3] = {
    { 0x200, 0x3c, 2 }, { 0x304, 0x54, 11 }, { 0x400, 0x80, 6 }, { 0x500, 0x98, 2 },
    { 0x508, 0xa0, 14 }, { 0x604, 0xe0, 2 }, { 0x640, 0x11c, 6 },
};

struct look_state {
    const volatile uint8_t *picture;            /* 720x480, bytes Y Y Cb Cr */
    uint32_t red, green, blue;                  /* Fuji's white balance */
    uint16_t level[256];                        /* light, 0 to 4095, behind each level of a point */
    uint8_t shown, taken;                       /* looks: on the picture, and when the points were */
    bool on;
};

static void look_show(struct look_state *l, unsigned slot)
{
    const struct look *k = &looks[slot];
    const uint32_t *w = k->words;
    uint32_t red = l->red * k->warm[0] >> 8, blue = l->blue * k->warm[1] >> 8;
    LOOK_REGISTER(0x200) = (red > 0x7fff ? 0x7fff : red) | l->green << 16;
    LOOK_REGISTER(0x204) = blue > 0x7fff ? 0x7fff : blue;
    for (int i = 0; i < 11; i++) LOOK_REGISTER(0x304 + 4 * i) = 512 << 16 | 512;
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

/* The 8-bit level for each of 1024 steps of light: Bezier segments, as the hardware does them. */
static void look_curve(const struct look *k, uint8_t *out)
{
    static const uint8_t width[9] = { 4, 4, 5, 6, 7, 7, 7, 8, 8 };      /* powers of 2 */
    const uint32_t *w = k->words + LOOK_MATRIX;
#define POINT(i) ((int)(w[(i) / 2] >> ((i) & 1 ? 16 : 0) & 0x3fff))
    for (int s = 0; s < 9; s++)
        for (int i = 0; i < 1 << width[s]; i++) {
            int p[4], t = i << (9 - width[s]);
            for (int j = 0; j < 4; j++) p[j] = POINT(3 * s + j);
            for (int n = 3; n; n--)
                for (int j = 0; j < n; j++) p[j] += (p[j + 1] - p[j]) * t >> 9;
            *out++ = p[0] >> 6;
        }
#undef POINT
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

static int look_part(const int16_t *m, const int *v)
{
    int x = (m[0] * v[0] + m[1] * v[1] + m[2] * v[2]) >> 10;
    return x < 0 ? 0 : x > 4095 ? 4095 : x;
}
static uint32_t look_byte(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static bool look_reversible(const struct look_state *l) { return l->on && looks[l->shown].back[0]; }

/* Take a point of the live picture for each pixel of a small one: 600x480 from the middle. A pair
 * of pixels is 4 bytes. Needs look_reversible. */
static void look_take(struct look_state *l)
{
    const uint8_t *curve = LOOK_CURVES[l->shown];
    for (int y = 0; y < KZ_THUMB_H; y++) {
        const volatile uint32_t *row = (const volatile uint32_t *)(l->picture + y * 20 / 3 * 1440) + 30;
        for (int x = 0; x < KZ_THUMB_W; x++) LOOK_POINTS[y][x] = row[x * 10 / 3];
    }
    for (int v = 0, at = 0; v < 256; v++) {
        while (at < 1023 && curve[at] < v) at++;
        l->level[v] = (uint16_t)(4 * at + 2);
    }
    l->taken = l->shown;
}

/* One row of the small pictures in every look: undo the look the points had, then do each of them. */
static void look_row(const struct look_state *l, struct kz_thumbnails *t, int y)
{
    const struct look *then = &looks[l->taken];
    const uint16_t *level = l->level;
    int reds = (int)(then->words[LOOK_WORDS - 2] & 0x1fff), blues = (int)(then->words[LOOK_WORDS - 1] & 0x1fff);
    reds = (int)divide(1436u << 10, reds);      /* 1.402 and 1.772 over the look's color */
    blues = (int)divide(1815u << 10, blues);
    for (int x = 0; x < KZ_THUMB_W; x++) {
        const uint8_t *p = (const uint8_t *)&LOOK_POINTS[y][x];
        int luma = p[0], red = (p[3] - 128) * reds >> 10, blue = (p[2] - 128) * blues >> 10, light[3], scene[3];
        light[0] = level[look_byte(luma + red)];
        light[1] = level[look_byte(luma - ((521 * red + 199 * blue) >> 10))];
        light[2] = level[look_byte(luma + blue)];
        for (int i = 0; i < 3; i++) scene[i] = look_part(then->back + 3 * i, light);
        for (int i = 0; i < LOOK_COUNT; i++) {
            const struct look *k = &looks[i];
            int r = LOOK_CURVES[i][look_part(k->light, scene) >> 2];
            int g = LOOK_CURVES[i][look_part(k->light + 3, scene) >> 2];
            int b = LOOK_CURVES[i][look_part(k->light + 6, scene) >> 2];
            int gray = (306 * r + 601 * g + 117 * b) >> 10;
            red = (r - gray) * (int)(k->words[LOOK_WORDS - 2] & 0x1fff) >> 10;
            blue = (b - gray) * (int)(k->words[LOOK_WORDS - 1] & 0x1fff) >> 10;
            t->slot[i][y * KZ_THUMB_W + x] = 0xff000000 | look_byte(gray + blue) << 16 |
                look_byte(gray - ((521 * red + 199 * blue) >> 10)) << 8 | look_byte(gray + red);
        }
    }
}
