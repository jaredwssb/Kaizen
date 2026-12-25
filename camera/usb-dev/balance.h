/* White balance of the live picture on an X-E2 4.11 that Kaizen holds, and so of Kaizen's own photos.
 * It starts from what Fuji measured last. */
#include "../xe2/balance.h"

static uint32_t balance_row, balance_next;      /* 0 between two looks at the picture; when the next one is */
static uint32_t balance_kept[2];                /* red and blue, for when Kaizen is back after Fuji's turn */

/* Most likely before the same scene. */
static void balance_start(struct look_state *l)
{
    if (!l->on || !balance_kept[0])
        return;
    l->red = balance_kept[0];
    l->blue = balance_kept[1];
    look_white(l, &looks[l->shown]);
    barrier();
}

/* One row of the picture per call, then at most one change. The gains a picture has are divided out
 * of it, so what comes out does not depend on them. */
static void balance_step(struct look_state *l, uint32_t ms)
{
    enum { STARTS = 10, AFTER_BACK = 30, ENDS = 3 /* in 1/256 of a stop: small differences do not count */, SOON = 1000 };
    static struct balance sum;
    static uint16_t level[256];
    static int color[2], red, blue;             /* the gains, as logarithms: from the rounded ones, small steps could go nowhere */
    static int was_red, was_blue;               /* the last step, and when it was */
    static uint32_t last, stepped;
    static uint8_t shown = 0xff;
    static bool moves, back;
    const struct look *k = &looks[l->shown];

    if (l->shown != shown || ms - last > 50) {  /* another look, or a photo or menu came between */
        shown = l->shown;
        balance_row = 0;
        balance_next = ms + LOOK_SHOWS;
        if (look_reversible(l)) {
            look_levels(LOOK_CURVES[shown], level);
            look_color(k, color);
        }
    }
    last = ms;
    if (!look_reversible(l) || (int32_t)(ms - balance_next) < 0)        /* black and white stays as it is */
        return;
    if (!balance_row) {
        sum = (struct balance){ 0 };
        if (!balance_kept[0]) {
            red = meter_log(l->red) - meter_log(BALANCE_RED);
            blue = meter_log(l->blue) - meter_log(BALANCE_BLUE);
        }
    }
    for (unsigned x = 0; x < METER_COLUMNS; x++) {
        uint32_t point = *(const volatile uint32_t *)(l->picture + LIVE_POINT(METER_LEFT + x * METER_STEP, METER_TOP + balance_row * METER_STEP));
        const uint8_t *p = (const uint8_t *)&point;
        int scene[3];
        if (look_undo(k, color, level, p, scene)) balance_point(&sum, scene, red, blue);
    }
    if (++balance_row < METER_ROWS)
        return;
    balance_row = 0;
    balance_next = ms + METER_EVERY;
    int more_red = balance_mean(sum.red, sum.weight) - red, more_blue = balance_mean(sum.blue, sum.weight) - blue;
    int most = more_red < 0 ? -more_red : more_red, other = more_blue < 0 ? -more_blue : more_blue;
    if (other > most) most = other;
    /* The steps get smaller, so one that goes back only comes from the points: with other gains others
     * count. That could go to and fro forever. */
    bool went = moves;
    if (ms - stepped < SOON && more_red * was_red + more_blue * was_blue < 0) back = true;
    moves = !(went && back) && most > (went ? ENDS : back ? AFTER_BACK : STARTS);
    if (!moves && balance_kept[0])
        return;
    if (!went) back = false;
    was_red = more_red;
    was_blue = more_blue;
    stepped = ms;
    if (balance_kept[0] && most > 8) {                  /* at once the first time, then little by little */
        more_red = more_red * 3 / 8;
        more_blue = more_blue * 3 / 8;
    }
    red += more_red;
    blue += more_blue;
    l->red = balance_kept[0] = meter_times(BALANCE_RED << 8, red) >> 8;
    l->blue = balance_kept[1] = meter_times(BALANCE_BLUE << 8, blue) >> 8;
    look_white(l, k);
}
