#include "xe2/meter.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

// Scenes in gray, 720 by 480, as parts of white. `light` is that of white, and `choice` what Fuji's software makes of the
// scene in the emulator: hundredths of a stop on its own scale.
enum shape { EVEN, HALVES, SKY, GROUND, SIDE, WINDOW, LAMP, FACE, LIT };
static const struct { enum shape shape; double light; int choice; } grays[] = {
    { EVEN, 96, 610 }, { EVEN, 48, 510 }, { EVEN, 24, 410 }, { EVEN, 12, 316 }, { EVEN, 3, 147 }, { EVEN, 1.44, 57 },
    { HALVES, 12, 284 }, { SKY, 12, 260 }, { SKY, 3, 64 }, { GROUND, 12, 277 }, { SIDE, 12, 280 },
    { WINDOW, 12, 204 }, { LAMP, 12, 149 }, { FACE, 12, 370 }, { FACE, 48, 566 }, { LIT, 12, 292 }, { LIT, 48, 474 },
};
static double part(enum shape shape, int x, int y)
{
    int round = (x - 360) * (x - 360) + (y - 240) * (y - 240);
    switch (shape) {
    case HALVES: return x < 360 ? 0.02 : 0.4;
    case SKY: return y < 160 ? 0.9 : 0.05;
    case GROUND: return y >= 320 ? 0.9 : 0.05;
    case SIDE: return x < 240 ? 0.9 : 0.05;
    case WINDOW: return abs(x - 200) < 80 && abs(y - 160) < 90 ? 0.9 : 0.05;
    case LAMP: return round < 45 * 45 ? 1 : 0.03;
    case FACE: return round < 110 * 110 ? 0.05 : 0.6;
    case LIT: return round < 110 * 110 ? 0.6 : 0.05;
    default: return 0.2;
    }
}

// Two colors that take turns: red, green and blue as Fuji measures them, in hundredths of a stop on its scale.
static const struct { int one[3], other[3], choice; } colors[] = {
    { { 611, 706, 400 }, { 179, 366, 21 }, 536 },   // leaves
    { { 769, 864, 558 }, { 338, 524, 181 }, 701 },   // leaves in the sun
    { { 535, 652, 454 }, { 478, 598, 407 }, 601 },   // leaves in the shade
    { { 546, 543, 546 }, { 525, 521, 520 }, 470 },   // a white wall
    { { 671, 453, 364 }, { 562, 317, 231 }, 494 },   // bricks
};

static int choice(double (*light)(int, int, int, int), int which, double most, int colored)
{
    static struct meter m;
    m = (struct meter){ 0 };
    double scale = 4000 / most;
    uint16_t weights[3];
    meter_weights(weights, METER_RED, METER_GREEN, METER_BLUE);
    for (unsigned row = 0; row < METER_ROWS; row++) {
        for (unsigned x = 0; x < METER_COLUMNS; x++) {
            int point[3];
            for (int i = 0; i < 3; i++)
                point[i] = (int)(scale * light(which, METER_LEFT + (int)x * METER_STEP, METER_TOP + (int)row * METER_STEP, i) + 0.5);
            meter_point(&m, x / 3, point);
        }
        meter_row(&m, row, weights);
    }
    double zero = 256 * log2(scale);
    return (int)lrint((meter_choose(&m, -(int)lrint(zero), colored) - zero) / 2.56);
}
static double gray(int which, int x, int y, int i)
{
    (void)i;
    return part(grays[which].shape, x, y) * grays[which].light * 5.49;
}
static double color(int which, int x, int y, int i)
{
    int odd = ((x - METER_LEFT) / (3 * METER_STEP) + (y - METER_TOP) / (2 * METER_STEP)) & 1;
    return pow(2, (odd ? colors[which].one[i] : colors[which].other[i]) / 100.0);
}

int test_meter(void);
int test_meter(void)
{
    int most = 0;
    for (unsigned i = 0; i < sizeof grays / sizeof *grays; i++) {
        int off = choice(gray, (int)i, grays[i].light * 5.49, 1) - grays[i].choice;
        if (abs(off) > most) most = abs(off);
        // An edge can fall between the six points of a field.
        assert(abs(off) <= (grays[i].shape == WINDOW || grays[i].shape == GROUND ? 22 : 8));
    }
    for (unsigned i = 0; i < sizeof colors / sizeof *colors; i++) {
        int off = choice(color, (int)i, 512, 1) - colors[i].choice;
        if (abs(off) > most) most = abs(off);
        assert(abs(off) <= 10);
    }
    // A picture without color cannot tell a white wall from anything else that is even.
    assert(abs(choice(gray, 1, 48 * 5.49, 0) - 572) <= 3);
    for (int tone = 0; tone < 16 * 255; tone += 5) {
        int back = meter_light(tone);
        assert(tone < 16 * 2 || abs(meter_tone(back) * 16 - tone) <= 17);
    }
    assert(meter_tone(-1) == 0 && meter_tone(12 * 256) == 255 && meter_tone(100000) == 255 && meter_light(16 * 255) == 12 * 256);

    for (uint32_t v = 1; v < 1u << 23; v += 1 + v / 50)
        assert(fabs(meter_log(v) - 256 * log2(v)) < 4);
    for (int stops = -1024; stops <= 1024; stops += 3) {
        double exact = 100000 * pow(2, stops / 256.0);
        assert(fabs(meter_times(100000, stops) - exact) < exact * 0.006 + 1);
    }

    // What a gray of known light looks like in the picture comes back as that light, whatever the
    // look and its dynamic range.
    static uint8_t curve[1024];
    static uint16_t lift[1024], film[256];
    double worst = 0;
    for (unsigned look = 0; look < sizeof looks / sizeof *looks; look++) {
        look_curve(&looks[look], curve);
        for (unsigned range = 0; range < LOOK_RANGES; range++) {
            look_lift(look_lifts[range], lift);
            meter_film(film, curve, look_lifts[range]);
            for (unsigned level = 1; level < 256; level++) assert(film[level] >= film[level - 1]);
            assert(film[255] <= 4095);
            for (double light = 128 >> range; light < 2600 >> range; light *= 1.1) {
                int v = (int)light, at = v / 4 * lift[v / 4] / 512 * 4;
                uint32_t rgb = look_pixel(&looks[look], curve, (const int[3]){ at, at, at });
                int picture = (int)(0.299 * (rgb & 255) + 0.587 * (rgb >> 8 & 255) + 0.114 * (rgb >> 16 & 255) + 0.5);
                double off = 256 * log2(film[picture] / (v + 0.5));
                if (fabs(off) > worst) worst = fabs(off);
            }
        }
    }
    printf("PASS  Metering: within %.2f stops of Fuji's choice for 22 scenes, light of a gray known within %.2f with seven looks at three dynamic ranges (host)\n",
           most / 100.0, worst / METER_STOP);
    assert(worst < METER_STOP / 4);
    return 0;
}
