/* Brightness of the live picture on an X-E2 4.11 that Kaizen holds. The hardware goes on writing
 * each frame to RAM and showing it, without software. Kaizen meters that picture and changes the
 * sensor's exposure time and gain. The frame rate stays, and Fuji's values go back on leaving. */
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
struct exposure {
    const volatile uint8_t *picture;            /* 720x480, bytes Y Y Cb Cr */
    uint32_t rest, lines, fuji_rest, fuji_lines, luma, target, changes, trouble;
    uint32_t next_rest, gain_at;                /* a gain that waits for the exposure time before it */
    uint32_t row, sum, next;
    int thirds;                                 /* of a stop, from the compensation dial */
    uint32_t least, most;                       /* light the photo can get */
    /* How much more of it than the sensor gets the picture shows, to leave room for highlights: 512
     * to 2048 for 1 to 4 times. What the sensor has, what the picture has, and where both go. */
    uint32_t times, shown, wanted, step_at;
    bool on, sending, waiting;
};

static uint32_t divide(uint32_t a, uint32_t b)
{
    uint32_t q = 0;
    for (int i = 31; i >= 0; i--)
        if (a >> i >= b) {
            a -= b << i;
            q |= 1u << i;
        }
    return q;
}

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
    *e = (struct exposure){ .picture = (const volatile uint8_t *)((PICTURE_POINTER & 0x3ffffff0) | 0x40000000u),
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

/* The average to reach. A stop more light raises it by about a third, through the picture's curve. */
static uint32_t exposure_aim(const struct exposure *e)
{
    static const uint8_t times[19] = { 25, 28, 31, 34, 38, 42, 47, 52, 58, 64,      /* 64ths, 2 ^ 0.15 a third */
                                       71, 79, 87, 97, 108, 119, 133, 147, 163 };
    uint32_t aim = e->target * times[e->thirds + 9] / 64;
    return aim > 225 ? 225 : aim;
}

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
    enum { ROWS = 30, COLUMNS = 45 };
    if (!e->on || !exposure_settled(e, ms))
        return;
    if (e->times != e->wanted || e->times != e->shown) {
        /* More or less room above the same picture, in eighths of a stop: the sensor's part shows a
         * frame or two later than the picture's, and that much does not flash. */
        if ((int32_t)(ms - e->step_at) < 0)
            return;
        e->shown = e->times;
        e->row = e->sum = 0;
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
    for (int x = 0; x < COLUMNS; x++)
        e->sum += e->picture[(8 + e->row * 16) * 1440 + 16 + x * 32];
    if (++e->row < ROWS)
        return;
    e->luma = divide(e->sum, ROWS * COLUMNS);
    e->row = e->sum = 0;
    e->next = ms + METER_EVERY;                 /* by then the change shows in the picture */
    if (!e->target)                             /* keep what Fuji aimed for, within reason */
        e->target = e->luma < 60 ? 60 : e->luma > 130 ? 130 : e->luma;
    uint32_t aim = exposure_aim(e), light = exposure_light(e);
    bool off = e->luma * 16 < aim * 15 || e->luma * 16 > aim * 17;
    if (e->least != e->most && (off || light < e->least - e->least / 32 || light > e->most + e->most / 32)) {
        if (off)
            light = divide(light * (aim + 1), e->luma + 1);
        exposure_give(e, light, ms);
    }
}

/* False if Fuji's values could not be put back. */
static bool exposure_stop(struct exposure *e, struct clock *c)
{
    if (!e->on)
        return true;
    e->on = e->waiting = false;                 /* a gain still waiting is not wanted any more */
    for (int again = 0; again < 2; again++) {
        for (uint32_t began = tick(c); !exposure_settled(e, tick(c));)
            if (tick(c) - began > 20 + FRAME_MS)
                return false;
        if (!again)
            exposure_set(e, e->fuji_lines, e->fuji_rest, tick(c));
    }
    return true;
}
