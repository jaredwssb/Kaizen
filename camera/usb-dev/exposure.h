/* Brightness of the live picture on an X-E2 4.11 that Kaizen holds. The hardware goes on writing
 * each frame to RAM and showing it, without software. Kaizen meters that picture and changes the
 * sensor's exposure time and gain. The frame rate stays, and Fuji's values go back on leaving. */
#include "../xe2/meter.h"
#define SENSOR(o) REG(0xfff10000u + (o))        /* the image input, which also sends to the sensor */
#define PICTURE_POINTER REG(0x40c7c180u)
#define FUJI_SENSOR ((const volatile uint32_t *)0x162d26cu)     /* Fuji's copy: register, value, ... */
#define FUJI(n) (FUJI_SENSOR[2 * (n) + 1])
#define FUJI_GAIN(i) (FUJI(0x32 + 2 * (i)) | FUJI(0x33 + 2 * (i)) << 8)
#define SENSOR_LIST 0x3f8000u                   /* unused RAM between the stack and the menu */

/* The gain is 4095 / rest. Fuji never goes past 259, about 16 times. A frame is 857 lines of
 * 21.4 us, and the sensor is told the line to start on, so the time is 857 - start. */
enum { REST_LEAST = 259, REST_MOST = 4095, FRAME = 857, LINES_LEAST = 1, LINES_MOST = FRAME - 1,
       LINES_USUAL = 465 /* 1/100 s, as Fuji has it indoors */,
       FRAME_MS = 19, METER_EVERY = 110 /* ms, 6 frames */ };

/* A place in the live picture, by where that is on the LCD: 720x480, bytes Y Y Cb Cr, x and y even
 * or not. For the viewfinder the picture is 1024x682. */
#ifdef KZ_XE2_COLD
static struct { uint16_t scale, line; } live = { 64, 1440 };
#define LIVE_POINT(x, y) (((y) * live.scale >> 6) * live.line + ((x) * live.scale >> 7) * 4)
#else
#define LIVE_POINT(x, y) ((y) * 1440 + (x) * 2)
#endif

struct exposure {
    const volatile uint8_t *picture;
    uint32_t rest, lines, fuji_rest, fuji_lines, luma, changes, trouble;
    uint32_t next_rest, gain_at;                /* a gain that waits for the exposure time before it */
    uint32_t row, levels, next;
    int thirds, off;                            /* of a stop, from the compensation dial. How far off it is */
    const struct look *look;                    /* of the picture, with its curve and lift: see meter_film */
    const uint8_t *curve;
    const uint32_t *lift;
    uint16_t film[256];
    int color[2];
    uint32_t white[3];                          /* the picture's gains for red, green and blue */
    uint16_t weights[3];
    struct { const uint8_t *curve; uint32_t times; int thirds; } filmed;
    struct meter meter;
    int aperture;                               /* stops from F1, in 1/256, where a lens tells it */
    uint32_t light;                             /* from before Fuji's last turn, or for its next one */
    uint32_t need;                              /* light for filmed.thirds, whatever the limits, or 0 */
    uint32_t least, most;                       /* light the photo can get */
    /* How much more of it than the sensor gets the picture shows, to leave room for highlights: 512
     * to 2048 for 1 to 4 times. What the sensor has, what the picture has, and where both go. */
    uint32_t times, shown, wanted, step_at;
    bool on, sending, waiting;
};

/* Fuji's order for a list of register writes. Poll exposure_sent until it is done. */
static void exposure_send(struct exposure *e, uint8_t (*writes)[2], uint32_t count)
{
    volatile uint32_t *list = (volatile uint32_t *)(SENSOR_LIST | 0x40000000u);
    for (uint32_t i = 0; i < count; i++) {
        list[2 * i] = 0x81 | writes[i][0] << 8 | writes[i][1] << 16;
        list[2 * i + 1] = 0;
    }
    barrier();
    SENSOR(0x98) = 0;
    SENSOR(0x9c) = (count - 1) << 16 | 2;
    SENSOR(0x140) = 0;
    SENSOR(0x174) = SENSOR_LIST;
    SENSOR(0x178) = 0;
    SENSOR(0x15c) = 7;
    SENSOR(0x154) = 0x10001;
    SENSOR(0x94) = 1;
    e->sending = true;
}

static void exposure_gain(struct exposure *e, uint32_t rest)
{
    uint8_t writes[8][2];
    for (int i = 0; i < 4; i++) {
        uint32_t code = rest == e->fuji_rest ? FUJI_GAIN(i) : REST_MOST - rest;
        for (int high = 0; high < 2; high++) {
            writes[2 * i + high][0] = (uint8_t)(0x32 + 2 * i + high);
            writes[2 * i + high][1] = (uint8_t)(code >> 8 * high);
        }
    }
    exposure_send(e, writes, 8);
    e->rest = rest;
}

static void exposure_time(struct exposure *e, uint32_t lines)
{
    uint32_t start = FRAME - lines;
    uint8_t writes[5][2] = { { 1, 0x80 }, { 2, 0 }, { 3, 0 }, { 5, (uint8_t)start }, { 6, (uint8_t)(start >> 8) } };
    exposure_send(e, writes, 5);
    e->lines = lines;
}

/* The time shows a frame later than the gain, so it goes first and the gain a frame after it. */
static void exposure_set(struct exposure *e, uint32_t lines, uint32_t rest, uint32_t ms)
{
    e->waiting = false;
    e->changes++;
    if (lines == e->lines) {
        if (rest != e->rest)
            exposure_gain(e, rest);
        return;
    }
    exposure_time(e, lines);
    e->waiting = rest != e->rest;
    e->next_rest = rest;
    e->gain_at = ms + FRAME_MS;
}

static bool exposure_sent(struct exposure *e)
{
    if (e->sending && !(SENSOR(0x94) & 1)) {
        SENSOR(0x94) = 0;
        SENSOR(0x15c) = 7;
        SENSOR(0x154) = 0;
        e->sending = false;
    }
    return !e->sending;
}

/* True once everything asked for has gone to the sensor. */
static bool exposure_settled(struct exposure *e, uint32_t ms)
{
    if (!exposure_sent(e))
        return false;
    if (e->waiting && (int32_t)(ms - e->gain_at) >= 0) {
        e->waiting = false;
        exposure_gain(e, e->next_rest);
    }
    return !e->waiting && !e->sending;
}

/* What keeps Kaizen from the exposure: 0 nothing, 1 no picture, 2 a list on its way to the sensor,
 * 3 the image input is not running, 4 an unknown exposure time, 5 an unknown list, 6 unknown gains. */
static uint32_t exposure_trouble(void)
{
    uint32_t picture = PICTURE_POINTER & 0x3ffffff0, start = FUJI(5) | FUJI(6) << 8, first = FUJI_GAIN(0);
    if (picture < 0x2000000 || picture >= 0x10000000)
        return 1;
    if (SENSOR(0x94) & 1)
        return 2;
    if (SENSOR(0x170) != 0x101000)
        return 3;
    if (!start || start >= FRAME || FUJI(1) != 0x80 || FUJI(2) || FUJI(3))
        return 4;
    for (uint32_t n = 0; n < 0x3a; n++)
        if (FUJI_SENSOR[2 * n] != n)
            return 5;
    for (int i = 0; i < 4; i++)                 /* one per color channel, at times a little apart */
        if (FUJI_GAIN(i) > REST_MOST - REST_LEAST || FUJI_GAIN(i) + 64 < first || FUJI_GAIN(i) > first + 64)
            return 6;
    return 0;
}

/* With Fuji paused. Stays off if anything is not as expected. */
static void exposure_start(struct exposure *e)
{
    *e = (struct exposure){ .light = e->light, .picture = (const volatile uint8_t *)((PICTURE_POINTER & 0x3ffffff0) | 0x40000000u),
                            .trouble = exposure_trouble() };
    if (e->trouble)
        return;
    e->rest = e->fuji_rest = REST_MOST - FUJI_GAIN(0);
    e->lines = e->fuji_lines = FRAME - (FUJI(5) | FUJI(6) << 8);
    e->times = e->shown = e->wanted = 512;
    e->on = true;
}

/* The light wanted, in sixteenths of a line at gain 1: first the usual time with more or less gain,
 * then a shorter time once there is no gain left, or a longer one once there is no more. */
enum { LIGHT_MOST = LINES_MOST * 16 * 16 };
static void exposure_choose(uint32_t light, uint32_t *lines, uint32_t *rest)
{
    light = light > LIGHT_MOST ? LIGHT_MOST : light < 16 * LINES_LEAST ? 16 * LINES_LEAST : light;
    *lines = light / 16 > LINES_USUAL ? LINES_USUAL : light / 16;
    *rest = divide(*lines * 16 * REST_MOST, light);
    if (*rest < REST_LEAST) {
        *rest = REST_LEAST;
        *lines = divide(light * REST_LEAST, 16 * REST_MOST);
        *lines = *lines > LINES_MOST ? LINES_MOST : *lines;
    }
}

/* Light in sixteenths of a line at gain 1, as a photo of one second at ISO 200 gets it. Measured: Fuji
 * chose 1/19 s at ISO 1600 where this picture needed 465 lines at gain 15.8. */
enum { LIGHT_SECOND = 281700, LIGHT_ANY = 0xffffffffu >> 8 };

/* As the picture shows it, so with what it adds to the sensor's. Then the other way round, within
 * what the photo can get. */
static uint32_t exposure_light(const struct exposure *e)
{
    return divide(e->lines * 16 * REST_MOST, e->rest) * (e->times >> 6) >> 3;
}
static void exposure_give(struct exposure *e, uint32_t light, uint32_t ms)
{
    uint32_t lines, rest;
    light = light < e->least ? e->least : light > e->most ? e->most : light;
    light = light > 4 * LIGHT_MOST ? 4 * LIGHT_MOST : light;
    exposure_choose(divide(light << 9, e->times), &lines, &rest);
    if (rest != e->rest || lines != e->lines)
        exposure_set(e, lines, rest, ms);
}

/* A little at a time: one row of the picture per call, then at most one change. */
static void exposure_step(struct exposure *e, uint32_t ms)
{
    if (!e->on || !exposure_settled(e, ms))
        return;
    if (e->light) {                             /* Kaizen is back, most likely before the same scene */
        exposure_give(e, e->light, ms);
        e->light = 0;
        e->filmed.curve = e->curve;
        e->next = ms + METER_EVERY;
        return;
    }
    if (e->times != e->wanted || e->times != e->shown) {
        /* More or less room above the same picture, in eighths of a stop: the sensor's part shows a
         * frame or two later than the picture's, and that much does not flash. */
        if ((int32_t)(ms - e->step_at) < 0)
            return;
        e->shown = e->times;
        e->row = 0;
        e->next = ms + METER_EVERY;
        if (e->times == e->wanted)
            return;
        uint32_t light = exposure_light(e);
        if (e->times < e->wanted) e->times += e->times < 1024 ? 64 : 128;
        else e->times -= e->times <= 1024 ? 64 : 128;
        exposure_give(e, light, ms);
        e->step_at = ms + FRAME_MS;
        return;
    }
    if ((int32_t)(ms - e->next) < 0)
        return;
    if (e->least == e->most) {                  /* nothing is automatic: show just that */
        uint32_t changes = e->changes;
        exposure_give(e, e->least, ms);
        if (e->changes != changes)
            return;
    }
    if (!e->curve)                              /* Fuji's film: stay as it is */
        return;
    if (e->curve != e->filmed.curve) {          /* by then the picture has it */
        e->filmed.curve = e->curve;
        e->filmed.times = 0;
        e->row = 0;
        e->next = ms + METER_EVERY;
        return;
    }
    if (!e->row) {
        if (e->times != e->filmed.times) {
            meter_film(e->film, e->curve, e->lift);
            if (e->look->back[0]) look_color(e->look, e->color);
        }
        if (e->need < 1u << 23)
            e->need = meter_times(e->need, (e->thirds - e->filmed.thirds) * METER_STOP / 3);
        e->filmed.times = e->times;
        e->filmed.thirds = e->thirds;
        e->levels = 0;
        if (e->look->back[0]) meter_weights(e->weights, e->white[0], e->white[1], e->white[2]);
        else meter_weights(e->weights, METER_RED, METER_GREEN, METER_BLUE);
        e->meter = (struct meter){ 0 };
    }
    for (unsigned x = 0; x < METER_COLUMNS; x++) {
        uint32_t point = *(const volatile uint32_t *)(e->picture + LIVE_POINT(METER_LEFT + x * METER_STEP, METER_TOP + e->row * METER_STEP));
        int light[3];
        if (e->look->back[0]) look_undo(e->look, e->color, e->film, (const uint8_t *)&point, light);
        else light[0] = light[1] = light[2] = e->film[point & 255];
        e->levels += point & 255;
        meter_point(&e->meter, x * 171 >> 9, light);            /* x / 3 */
    }
    meter_row(&e->meter, e->row, e->weights);
    if (++e->row < METER_ROWS)
        return;
    e->luma = divide(e->levels, METER_ROWS * METER_COLUMNS);
    uint32_t light = exposure_light(e);
    int range = meter_log(e->times) - meter_log(512);
    e->off = meter_choose(&e->meter, METER_BRIGHT + e->aperture + range - meter_log(light), e->look->back[0] != 0) +
        range - METER_AIM - e->filmed.thirds * METER_STOP / 3;
    e->row = 0;
    e->next = ms + METER_EVERY;                 /* by then the change shows in the picture */
    bool off = e->off < -METER_STOP / 8 || e->off > METER_STOP / 8;
    bool past = light < e->least - e->least / 32 || light > e->most + e->most / 32;
    if (off)
        light = meter_times(light, -e->off);
    e->need = light;
    if (e->least != e->most && (off || past))
        exposure_give(e, light, ms);
}

/* The scene can have changed since Fuji last measured it, and at the half-press Fuji locks the exposure
 * with that old measurement: its next one comes too late. So it gets Kaizen's, and the photo the light
 * that the picture has, or would have without the limits of its look. Fuji counts in hundredths of a stop, more for a brighter scene. It adds what it
 * measured in a frame to that frame's exposure, from a list that moves up with each frame. The change
 * is to the entry that the old measurement meets, so it is gone after that. And with less than a stop
 * of difference Fuji would keep the exposure of its own last live picture, if it still had one. */
#define FUJI_FRAMES(n) (*(volatile int16_t *)(0x17d8c76u + 0x524 * (n)))        /* aperture and time. 3: the newest */
#define FUJI_SCENE (*(const volatile int16_t *)0x15d6130u)                      /* how bright the scene was */
#define FUJI_KEPT REG(0x4199f740)                       /* 1: a live picture's exposure that it could keep */
enum { FUJI_LINE = 141 /* from the light of a line at gain 1 to Fuji's scale */ };
static void exposure_tell(const struct exposure *e)
{
    if (!e->need || e->least == e->most)
        return;
    int stops = meter_log(16 * e->fuji_lines) - meter_log(e->need);
    int scene = FUJI_FRAMES(3) + stops * 25 / 64 + e->filmed.thirds * 100 / 3 - FUJI_LINE, change = scene - FUJI_SCENE;
    if (change <= -3000 || change >= 3000)
        return;
    FUJI_FRAMES(2) = (int16_t)(FUJI_FRAMES(2) + change);
    FUJI_KEPT = 0;
}

/* False if Fuji's values could not be put back. */
static bool exposure_stop(struct exposure *e, struct clock *c)
{
    if (!e->on)
        return true;
    e->light = e->need ? e->need : exposure_light(e);
    e->on = e->waiting = false;                 /* a gain still waiting is not wanted any more */
    for (int again = 0; again < 2; again++) {
        for (uint32_t began = tick(c); !exposure_settled(e, tick(c));)
            if (tick(c) - began > 20 + FRAME_MS)
                return false;
        if (!again)
            exposure_set(e, e->fuji_lines, e->fuji_rest, tick(c));
    }
    exposure_tell(e);
    return true;
}
