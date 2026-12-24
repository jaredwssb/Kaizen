/* Brightness of the live picture on an X-E2 4.11 that Kaizen holds. The hardware goes on writing
 * each frame to RAM and showing it, without software. Kaizen meters that picture and changes the
 * sensor's gain; the exposure time stays as Fuji left it. Fuji's gain goes back on leaving. */
#define SENSOR(o) REG(0xfff10000u + (o))        /* the image input, which also sends to the sensor */
#define PICTURE_POINTER REG(0x40c7c180u)
#define FUJI_LIST ((volatile uint8_t *)0x4199fcc0u)     /* the last commands Fuji sent */
#define GAIN_LIST 0x3f8000u                     /* unused RAM between the stack and the menu */

/* The sensor's gain is 4095 / rest. Fuji never goes past 259, about 16 times. */
enum { REST_LEAST = 259, REST_MOST = 4095, GAIN_COMMANDS = 8, METER_EVERY = 110 /* ms, 6 frames */ };
struct exposure {
    const volatile uint8_t *picture;            /* 720x480, bytes Y Y Cb Cr */
    uint32_t rest, fuji_rest, luma, target, changes;
    uint32_t row, sum, next;
    bool on, sending;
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
static void exposure_send(struct exposure *e, uint32_t rest)
{
    volatile uint8_t *list = (volatile uint8_t *)(GAIN_LIST | 0x40000000u);
    uint32_t code = 4095 - rest;
    for (int i = 0; i < GAIN_COMMANDS; i++) {   /* registers 0x32 to 0x39: four gains, low byte first */
        *(volatile uint32_t *)(list + 8 * i) = 0x81 | (0x32u + i) << 8 | (code >> (i & 1 ? 8 : 0) & 255) << 16;
        *(volatile uint32_t *)(list + 8 * i + 4) = 0;
    }
    barrier();
    SENSOR(0x98) = 0;
    SENSOR(0x9c) = (GAIN_COMMANDS - 1) << 16 | 2;
    SENSOR(0x140) = 0;
    SENSOR(0x174) = GAIN_LIST;
    SENSOR(0x178) = 0;
    SENSOR(0x15c) = 7;
    SENSOR(0x154) = 0x10001;
    SENSOR(0x94) = 1;
    e->rest = rest;
    e->sending = true;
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

/* With Fuji paused. Stays off if anything is not as expected. */
static void exposure_start(struct exposure *e)
{
    uint32_t picture = PICTURE_POINTER & 0x3ffffff0, code = FUJI_LIST[2] | FUJI_LIST[10] << 8;
    *e = (struct exposure){ .picture = (const volatile uint8_t *)(picture | 0x40000000u) };
    if (picture < 0x2000000 || picture >= 0x10000000 || SENSOR(0x94) & 1 || SENSOR(0x170) != 0x101000 ||
        code > 4095 - REST_LEAST)
        return;
    for (int i = 0; i < GAIN_COMMANDS; i++)
        if (FUJI_LIST[8 * i] != 0x81 || FUJI_LIST[8 * i + 1] != 0x32 + i || FUJI_LIST[8 * i + 2] != FUJI_LIST[i & 1 ? 10 : 2])
            return;
    e->rest = e->fuji_rest = 4095 - code;
    e->on = true;
}

/* A little at a time: one row of the picture per call, then at most one change of gain. */
static void exposure_step(struct exposure *e, uint32_t ms)
{
    enum { ROWS = 30, COLUMNS = 45 };
    if (!e->on || !exposure_sent(e) || (int32_t)(ms - e->next) < 0)
        return;
    for (int x = 0; x < COLUMNS; x++)
        e->sum += e->picture[(8 + e->row * 16) * 1440 + 16 + x * 32];
    if (++e->row < ROWS)
        return;
    e->luma = divide(e->sum, ROWS * COLUMNS);
    e->row = e->sum = 0;
    e->next = ms + METER_EVERY;                 /* by then the change shows in the picture */
    if (!e->target)                             /* keep what Fuji aimed for, within reason */
        e->target = e->luma < 60 ? 60 : e->luma > 130 ? 130 : e->luma;
    if (e->luma * 16 < e->target * 15 || e->luma * 16 > e->target * 17) {
        uint32_t rest = divide(e->rest * (e->luma + 1), e->target + 1);
        rest = rest < REST_LEAST ? REST_LEAST : rest > REST_MOST ? REST_MOST : rest;
        if (rest != e->rest) {
            exposure_send(e, rest);
            e->changes++;
        }
    }
}

/* False if Fuji's gain could not be put back. */
static bool exposure_stop(struct exposure *e, struct clock *c)
{
    if (!e->on)
        return true;
    e->on = false;
    for (int again = 0; again < 2; again++) {
        for (uint32_t began = tick(c); !exposure_sent(e);)
            if (tick(c) - began > 20)
                return false;
        if (!again && e->rest != e->fuji_rest)
            exposure_send(e, e->fuji_rest);
    }
    return true;
}
