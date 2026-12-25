#include "xe2/balance.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int test_balance(void);

// Gains that make a light white, in stops more than the usual ones: 2500, 2856, 3600, 5500 and 7500 K
// for this sensor by its published color matrix, and the usual light.
static const double lights[][2] = { { -0.75, 0.74 }, { -0.55, 0.48 }, { -0.25, 0.11 }, { 0, 0 }, { 0.19, -0.35 }, { 0.39, -0.61 } };

struct thing {
    double red, green, blue;
    int points;
};

// A scene of these things in a light, as the picture shows it with some gains. How far off is the answer?
static double off(const struct thing *things, int count, const double *light, const double *gains)
{
    struct balance sum = { 0 };
    int red = (int)lround(256 * gains[0]), blue = (int)lround(256 * gains[1]);
    for (int i = 0; i < count; i++)
        for (int n = 0; n < things[i].points; n++) {
            double shade = 0.3 + 0.7 * n / things[i].points;
            int scene[3] = { (int)(4095 * shade * things[i].red * pow(2, gains[0] - light[0])), (int)(4095 * shade * things[i].green),
                             (int)(4095 * shade * things[i].blue * pow(2, gains[1] - light[1])) };
            if (scene[0] < 4000 && scene[1] < 4000 && scene[2] < 4000) balance_point(&sum, scene, red, blue);
        }
    return hypot(balance_mean(sum.red, sum.weight) / 256.0 - light[0], balance_mean(sum.blue, sum.weight) / 256.0 - light[1]);
}

int test_balance(void)
{
    enum { ALL = METER_ROWS * METER_COLUMNS, LIGHTS = sizeof lights / sizeof *lights };
    static const struct thing gray = { 0.4, 0.4, 0.4, ALL };
    static const struct thing garden[] = { { 0.08, 0.3, 0.05, 700 }, { 0.6, 0.05, 0.05, 150 }, { 0.4, 0.4, 0.4, 500 } };
    static const struct thing lawn = { 0.08, 0.3, 0.04, ALL }, dark = { 0.01, 0.01, 0.01, ALL };
    static const double usual[2] = { 0, 0 };
    double worst = 0, colored = 0, spread = 0;
    for (int i = 0; i < LIGHTS; i++) {
        double least = 9, most = 0;
        for (int j = 0; j < LIGHTS; j++) {      // whatever gains the picture has
            double d = off(&gray, 1, lights[i], lights[j]), g = off(garden, 3, lights[i], lights[j]);
            worst = fmax(worst, d);
            colored = fmax(colored, g);
            least = fmin(least, d);
            most = fmax(most, d);
        }
        spread = fmax(spread, most - least);
    }
    assert(worst < 0.1 && colored < 0.2 && spread < 0.05);

    // Nothing to go by: the usual light, and no division by nothing.
    assert(off(&lawn, 1, usual, usual) < 0.02 && off(&dark, 1, usual, usual) < 0.02 && off(NULL, 0, usual, usual) == 0);
    assert(balance_mean(-1000000, 0) == -(1000000 / BALANCE_USUAL) && balance_mean(INT32_MAX, 0) == 1023);

    // The largest sums fit: the brightest points at the end of the line.
    struct balance sum = { 0 };
    for (int n = 0; n < 4000; n++) balance_point(&sum, (const int[3]){ 3999, 2100, 3999 }, -192 + 238, 189 + 238);
    assert(sum.red < 0 && sum.blue > 0 && sum.weight > 4000 * 200);
    printf("PASS  White balance: gray in six lights within %.2f stops, between colored things %.2f (host)\n", worst, colored);
    return 0;
}
