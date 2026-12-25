#include "xe2/meter.h"


#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int test_meter(void);
int test_meter(void)
{
    unsigned points = 0;
    for (unsigned y = 0; y < METER_ROWS; y++)
        for (unsigned x = 0; x < METER_COLUMNS; x++) {
            points += meter_weight(y, x);
            assert(meter_weight(y, x) == meter_weight(METER_ROWS - 1 - y, x) && meter_weight(y, x) == meter_weight(y, METER_COLUMNS - 1 - x));
        }
    assert(points == METER_POINTS && meter_weight(0, 22) == 1 && meter_weight(15, 0) == 1 && meter_weight(15, 22) == 4);

    for (uint32_t v = 1; v < 1u << 23; v += 1 + v / 50)
        assert(fabs(meter_log(v) - 256 * log2(v)) < 4);
    for (int stops = -1024; stops <= 1024; stops += 3) {
        double exact = 100000 * pow(2, stops / 256.0);
        assert(fabs(meter_times(100000, stops) - exact) < exact * 0.006 + 1);
    }

    // What a gray of known light looks like in the picture comes back as that light, whatever the
    // look, its dynamic range and the exposure compensation.
    static uint8_t curve[1024];
    static uint16_t lift[1024], stops[256];
    double worst = 0;
    for (unsigned look = 0; look < sizeof looks / sizeof *looks; look++) {
        look_curve(&looks[look], curve);
        for (unsigned range = 0; range < LOOK_RANGES; range++) {
            look_lift(look_lifts[range], lift);
            for (int thirds = -9; thirds <= 9; thirds += 3) {
                meter_film(stops, curve, look_lifts[range], 512u << range, thirds);
                for (unsigned level = 1; level < 256; level++) assert(stops[level] >= stops[level - 1]);
                for (double light = METER_DARK; light < 2600; light *= 1.1) {
                    int v = (int)(light / (1 << range)), at = v / 4 * lift[v / 4] / 512 * 4;
                    uint32_t rgb = look_pixel(&looks[look], curve, (const int[3]){ at, at, at });
                    int picture = (int)(0.299 * (rgb & 255) + 0.587 * (rgb >> 8 & 255) + 0.114 * (rgb >> 16 & 255) + 0.5);
                    double off = stops[picture] - 256 * log2((v << range) * pow(2, -thirds / 3) + METER_DARK);
                    if (fabs(off) > worst) worst = fabs(off);
                }
            }
        }
    }
    assert(worst < METER_STOP / 6);
    printf("PASS  Metering: seven looks at three dynamic ranges, light known within %.2f stops (host)\n", worst / METER_STOP);
    return 0;
}
