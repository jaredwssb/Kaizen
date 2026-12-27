// X-E2 4.11 emulator only. One full sensor readout, taken by Kaizen while both
// of Fuji's cores are parked, with the electronic or the mechanical shutter. The order of
// register writes and the exposure steps are Fuji's for each.
#include "shutter.h"

enum { STILL_LINES = 3374, STILL_CLOCKS = 700, PIXEL_KHZ = 33000,
       MODE_COUNT = 90, STILL_MODE = 0x0c, STILL_RECEIVER = 2,
       // The second curtain can take one short frame before the full readout. Allow another for latency.
       MECHANICAL_WAIT_MS = (STILL_LINES + 2 * SHUTTER_LINES) * SHUTTER_CLOCKS / PIXEL_KHZ + 1,
       REST_200 = 2899, REST_STILL = 260 /* Fuji's gain at ISO 200 and its most: 4095 / rest */,
       BURST_LIVE_MS = FRAME_MS + 6 /* so that one live picture shows between two photos */ };
/* The sensor's modes: 90 pairs of register and value, always the same registers. */
#define STILL_TABLE ((const volatile uint32_t *)0x146f078u)
#define LIVE_TABLE ((const volatile uint32_t *)0x162da6cu)
/* The shutter button's two steps pull lines 10 and 11 of Fuji's core. While Fuji is parked a
 * press waits here and would become a second photo later. Writing ones forgets it. */
#define SHUTTER_WAITS REG(0xfffb30e0)
#define INPUT(o) REG(0xfff10000u + (o))
#define RECEIVER(o) REG(0xfff11000u + (o))      // takes in what the sensor sends, in front of INPUT
// The two outputs for live pictures. Stopped, they read 1.
#define PICTURE(i) REG(0xfff12000u + (i) * 0x1000u)
#define PICTURE_RUNS 0x10001
#define STILL_LAST (*(volatile uint16_t *)((shot_raw(still.slot) + KZ_DNG_BYTES - 2) | 0x40000000u))

// TRACE 19 is for comparisons: with 1 the shutter button takes these stills with the electronic
// shutter, with 2 it goes to Fuji, as in the build for the camera. 20 counts the files on
// the card, 21 has the last failure and 22 the time in ms until live view.

// What live view has and the still changes, then what consumes its frames.
static const uint32_t still_input[] = { 0x54, 0x58, 0x5c, 0x7c, 0x80, 0x84, 0x60, 0x64, 0x68,
                                        0x88, 0x8c, 0x90, 0x0c, 0x10, 0x28, 0x2c, 0x50, 0x78,
                                        /* RAW's window and channel, as Fuji's last photo left them */
                                        0x14, 0x18, 0x354, 0x358, 0x360, 0x35c };
static const uint32_t still_readers[] = { 0xfff18004, 0xfff18884, 0xfff188f8 };
enum { INPUTS = sizeof still_input / 4, WINDOW = INPUTS - 6, READERS = sizeof still_readers / 4 };

static struct {
    enum { STILL_READY, STILL_COUNTING, STILL_SETTLING, STILL_EARLY, STILL_EXPOSING, STILL_RETURNING,
           STILL_CLOSING, STILL_OPEN } state;
    struct curtains curtains;               /* of the mechanical shutter */
    uint32_t time /* in eighths of its lines, 0 until told to end */, frames, opened;
    uint32_t next_ms, next_part, frame, frame_rest, carry;  /* a frame in counts of the clock, and 33000ths of one */
    bool begun /* live view is not what it was */, crashed /* since then */, mechanical, dozes /* the sensor */, ends, let_go /* the button, since the shutter opened */;
    uint32_t input[INPUTS], reader[READERS], receiver /* its clock */, pictures /* that ran */;
    bool failed, stop_burst, battery_end;
    uint32_t pressed, captured, since, frame_ms, lines, rest, on /* the switch */;
    unsigned slot, waiting /* stills not stored yet, as shown, or KZ_ERASING */;
    uint32_t up;                            /* when the button was last down */
    struct kz_dng photo;
    bool held, ours /* this press, until it is over */, goes_on /* a burst */;
    uint32_t next;                          /* photo of it, not before */
    uint8_t notice;                         /* enum kz_notice, until the next press of anything */
    uint16_t seconds;                       /* so far, as shown for Bulb and Time */
} still;

static void still_notice(struct ui *u, enum kz_notice notice)
{
    u->redraw |= still.notice != notice;
    still.notice = notice;
}

static uint32_t still_was(uint32_t offset)
{
    for (unsigned i = 0; i < INPUTS; i++)
        if (still_input[i] == offset) return still.input[i];
    return 0;
}

static bool still_send(struct exposure *e, struct clock *c, uint8_t (*writes)[2], uint32_t count)
{
    exposure_send(e, writes, count);
    for (uint32_t began = tick(c); !exposure_sent(e);)
        if (tick(c) - began > 5) return false;
    return true;
}

// The sensor gets the frame clock from a pin, which rests high.
static void still_clock(bool on)
{
    if (!on) PIN_SET(5, 10, 1);
    PIN_USE(5, 10, on ? PIN_SPECIAL : PIN_PLAIN);
}

static void still_reset(void)
{
    INPUT(0) &= ~1u;                        /* the bit comes back */
    for (unsigned i = 0; i < 1000 && !(INPUT(0) & 1); i++) {}
}

static void still_stop_input(void)
{
    INPUT(0x38c) = 0;
    still_reset();
    still_clock(false);
}

// Three copies of columns, rows and field.
static void still_window(uint32_t clocks, uint32_t lines)
{
    for (unsigned i = 0; i < 9; i++)
        INPUT(still_input[i]) = i % 3 == 2 ? still.input[i] : (still.input[i] & ~0x3fffu) | ((i % 3 ? lines : clocks) - 1);
}

static bool still_power(struct exposure *e, struct clock *c, uint32_t value)
{
    uint8_t power[1][2] = { { 0, (uint8_t)value } };
    return still_send(e, c, power, 1);
}

static bool still_time(struct exposure *e, struct clock *c, uint32_t mode, uint32_t more, uint32_t start)
{
    uint8_t time[5][2] = { { 1, (uint8_t)mode }, { 2, (uint8_t)more }, { 3, 0 },
                           { 5, (uint8_t)start }, { 6, (uint8_t)(start >> 8) } };
    return still_send(e, c, time, 5);
}

static bool still_gain(struct exposure *e, struct clock *c, uint32_t rest, bool live)
{
    uint8_t gain[8][2];
    for (unsigned i = 0; i < 4; i++) {
        uint32_t code = live && rest == e->fuji_rest ? FUJI_GAIN(i) : REST_MOST - rest;
        for (unsigned high = 0; high < 2; high++) {
            gain[2 * i + high][0] = (uint8_t)(0x32 + 2 * i + high);
            gain[2 * i + high][1] = (uint8_t)(code >> 8 * high);
        }
    }
    return still_send(e, c, gain, 8);
}

static void still_run(void)
{
    still_clock(true);
    INPUT(0x4c) = 1;
    INPUT(0x48) = 1;
    barrier();
}

// The sensor's mode, from standby or while it runs.
enum still_table { TABLE_LIVE, TABLE_ELECTRONIC, TABLE_MECHANICAL };
static bool still_table(struct exposure *e, struct clock *c, enum still_table kind, bool standby)
{
    const volatile uint32_t *table = kind == TABLE_LIVE ? LIVE_TABLE : STILL_TABLE;
    uint8_t mode[MODE_COUNT][2];
    for (unsigned i = 0; i < MODE_COUNT; i++) {
        uint32_t at = table[2 * i];
        mode[i][0] = (uint8_t)at;
        mode[i][1] = (uint8_t)table[2 * i + 1];
        if (at == 0) mode[i][1] = (uint8_t)(mode[i][1] | (kind == TABLE_MECHANICAL ? 0x20 : 0) | standby);
        // The table is for the mechanical shutter. Fuji changes these three
        // for the electronic one, as live view has them.
        if (kind == TABLE_ELECTRONIC && at == 1) mode[i][1] = 0x80;
        if (kind == TABLE_ELECTRONIC && at == 0x4b) mode[i][1] = 0x65;
        if (kind == TABLE_ELECTRONIC && at == 0xf3) mode[i][1] = 0x90;
    }
    return still_send(e, c, mode, MODE_COUNT);
}

static void still_quiet(void)
{
    INPUT(0x48) = 0;
    INPUT(0x70) = 0;
    INPUT(0x30) = 0;
    INPUT(0x150) = 0;
    INPUT(0x250) = 0;
}

// The receiver has another clock for full frames than for live view. That changes while it stands still.
static void still_receiver(uint32_t clock)
{
    still_quiet();
    clocks_off(0x2c, 2);
    clocks_change(0x24, 7u << 28, clock << 28);
    clocks_on(0x2c, 2);
}
static void still_receives(void)
{
    still_reset();                          /* a frame asked for before the end of it would never come */
    RECEIVER(0) = 3;
    RECEIVER(0) = 2;
}

// Put the sensor and its receiver in another mode, starting from standby.
static bool still_mode(struct exposure *e, struct clock *c, bool still_on)
{
    uint32_t height = still_on ? STILL_LINES : FRAME, lines = still_on ? still.lines : e->lines, more = 0;
    uint32_t power = still_on ? STILL_MODE : LIVE_TABLE[1];
    if (still_on)
        for (uint32_t n = lines; n >= STILL_LINES; n -= STILL_LINES) more++;
    still_stop_input();
    RECEIVER(0) &= ~2u;
    if (!still_power(e, c, power | 1)) return false;
    still_receiver(still_on ? STILL_RECEIVER : still.receiver);
    if (still_on) still_window(STILL_CLOCKS, STILL_LINES);
    else for (unsigned i = 0; i < 9; i++) INPUT(still_input[i]) = still.input[i];
    if (!still_table(e, c, still_on ? TABLE_ELECTRONIC : TABLE_LIVE, true)) return false;
    INPUT(0x50) = still_on ? 0 : still_was(0x50);
    INPUT(0x78) = still_on ? 0 : still_was(0x78);
    if (!still_time(e, c, 0x80, more, height * (more + 1) - lines) || !still_gain(e, c, still_on ? still.rest : e->rest, !still_on) ||
        !still_power(e, c, power)) return false;
    INPUT(0x0c) = still_on ? 0x01110000 : still_was(0x0c);
    still_receives();
    INPUT(0x88) = still_on ? 0x00170329 : still_was(0x88);
    INPUT(0x8c) = still_on ? 0x000103f9 : still_was(0x8c);
    INPUT(0x10) = still_was(0x10);
    INPUT(0x28) = still_was(0x28);
    INPUT(0x2c) = still_was(0x2c);
    INPUT(0x38c) = still_on ? 0x10002 : 0x10003;    /* events. Reads mix in what is waiting */
    still_run();
    return true;
}

// Program a timing output. It goes over to its other level once, at this point of a frame.
static void still_curtain(unsigned n, uint32_t point, bool start)
{
    INPUT(CURTAIN(n)) = 3;
    INPUT(CURTAIN(n) + 4) = point;
    for (unsigned o = 8; o <= 16; o += 4) INPUT(CURTAIN(n) + o) = 0;
    if (start) INPUT(CURTAIN(n)) = 0x10003;
}

// Everything for an exposure with the mechanical shutter but the exposure: both magnets on, held by
// the timing outputs, and the sensor ready to collect light in all its lines at once.
static bool still_mechanical(struct exposure *e, struct clock *c)
{
    enum { MODE = STILL_MODE | 0x20, WAIT = 779 /* lines of the frames that nobody sees */ };
    still_stop_input();
    shutter_hold(true);
    RECEIVER(0) &= ~2u;
    if (!still_power(e, c, MODE | 1)) return false;
    still_receiver(STILL_RECEIVER);
    still_window(SHUTTER_CLOCKS, WAIT);
    if (!still_table(e, c, TABLE_MECHANICAL, true)) return false;
    INPUT(0x50) = 0;
    INPUT(0x78) = 0;
    if (!still_time(e, c, 0x80, 0, WAIT - 1) || !still_gain(e, c, still.rest, false)) return false;
    for (unsigned n = 0; n < 2; n++) still_curtain(n, 0, !(INPUT(CURTAIN(n)) >> 31));
    if (!still_power(e, c, MODE)) return false;
    INPUT(0x0c) = 0x01110000;
    still_receives();
    INPUT(0x88) = 0x00170000 | (SHUTTER_CLOCKS - 1);
    INPUT(0x8c) = 0x10000 | (WAIT - 1);
    INPUT(0x38c) = 0x10002;
    still_run();
    for (uint32_t began = tick(c); !(INPUT(CURTAIN(0)) >> 31 && INPUT(CURTAIN(1)) >> 31);)
        if (tick(c) - began > 40) return false;
    INPUT(0x38c) = 0;
    INPUT(0x48) = 0;
    INPUT(0x70) = 0;
    still_clock(false);
    still_window(SHUTTER_CLOCKS, still.curtains.lines);
    if (!still_table(e, c, TABLE_MECHANICAL, false) || !still_time(e, c, 0x84, 0, 1) || !still_gain(e, c, still.rest, false))
        return false;
    INPUT(0x8c) = 0x10000 | (SHUTTER_LINES - 1);
    still_curtain(0, still.curtains.first, true);
    still_curtain(1, still.curtains.second, !still.curtains.frames && still.time);
    shutter_hold(false);
    return true;
}

// The shutter's frames. The receiver tells when one begins only with an interrupt, and those are
// off, but it keeps time. Kaizen's clock says when to look after the next one.
static void still_next(uint32_t per_ms)
{
    still.next_part += still.frame;
    still.carry += still.frame_rest;
    if (still.carry >= PIXEL_KHZ) {
        still.carry -= PIXEL_KHZ;
        still.next_part++;
    }
    for (; still.next_part >= per_ms; still.next_part -= per_ms) still.next_ms++;
}

static bool still_frame(struct clock *c)
{
    tick(c);
    if ((int32_t)((c->ms - still.next_ms) * c->per_ms + c->part - still.next_part) < 0) return false;
    still_next(c->per_ms);
    INPUT(0x388) = 0;
    return true;
}

static void still_arm(void)
{
    INPUT(0x388) = 1;
    INPUT(0x38c) = 0x10003;
    INPUT(0x14) = KZ_RAW_W - 1;
    INPUT(0x18) = KZ_RAW_TOP << 16 | (KZ_RAW_H - 1);
    INPUT(0x28) = KZ_RAW_W / 2 - 1;
    INPUT(0x2c) = KZ_RAW_TOP + KZ_RAW_H - 2;
    INPUT(0x10) = 0x02020100;
    INPUT(0x354) = 0x300000;                /* 16 bits a sample, no interrupt */
    INPUT(0x358) = shot_raw(still.slot) + KZ_DNG_RAW;
    INPUT(0x360) = 0;
    INPUT(0x35c) = 1;
    INPUT(0x350) = 7;
    // A 14-bit sample cannot equal this. The last one of a frame arrives last.
    STILL_LAST = 0xffff;
    barrier();
    INPUT(4) = 1;
}

static void still_disarm(void)
{
    INPUT(4) = 0;
    INPUT(0x35c) = 0;
    INPUT(0x350) = 7;
    INPUT(0x35c) = 0;
    INPUT(0x350) = 7;                       /* the last frame is seen too */
    for (unsigned i = WINDOW; i < INPUTS; i++) INPUT(still_input[i]) = still.input[i];
    barrier();
}

// The still gets what the dials and the ISO say. What is automatic comes from
// the light in the live picture.
static bool still_exposure(const struct ui *u, const struct exposure *e)
{
    static const uint16_t dial[KZ_SPEED_COUNT] = {
        [KZ_SPEED_4] = 11786, [KZ_SPEED_8] = 5893, [KZ_SPEED_15] = 3136, [KZ_SPEED_30] = 1568,
        [KZ_SPEED_60] = 784, [KZ_SPEED_125] = 392, [KZ_SPEED_180] = 260, [KZ_SPEED_250] = 188,
        [KZ_SPEED_500] = 94, [KZ_SPEED_1000] = 47, [KZ_SPEED_2000] = 23, [KZ_SPEED_4000] = 12 };
    // Fuji's times for the mechanical shutter are powers of a half, in eighths of its lines.
    static const uint16_t eighths[KZ_SPEED_COUNT] = {
        [KZ_SPEED_4] = 44534, [KZ_SPEED_8] = 22267, [KZ_SPEED_15] = 11134, [KZ_SPEED_30] = 5567,
        [KZ_SPEED_60] = 2783, [KZ_SPEED_125] = 1392, [KZ_SPEED_180] = 984, [KZ_SPEED_250] = 696,
        [KZ_SPEED_500] = 348, [KZ_SPEED_1000] = 174, [KZ_SPEED_2000] = 87, [KZ_SPEED_4000] = 43 };
    enum { SLOW = 784 /* FUJI_SLOWEST. Longer only without more gain */ };
    const struct look *look = &looks[u->menu.committed[KZ_LOOK]];
    unsigned speed = u->dials.speed, choice = u->menu.committed[KZ_ISO], stops = ui_stops(u->menu.committed);
    uint32_t least = 200u << look->iso[0], most = 200u << look->iso[1];
    uint32_t iso = choice ? 100u << choice : least, lines = dial[speed < KZ_SPEED_COUNT ? speed : 0];
    bool endless = speed == KZ_SPEED_B || speed == KZ_SPEED_T;
    if (speed >= KZ_SPEED_COUNT || (endless && !still.mechanical)) return false;
    if (still.mechanical) lines = divide(eighths[speed] * SHUTTER_CLOCKS, 8 * STILL_CLOCKS);
    // One second at ISO 200 is LIGHT_SECOND, or 47143 lines. In 1/16 of a line:
    uint32_t wanted = divide(exposure_light(e) * 241, 90);
    if (speed == KZ_SPEED_A) {
        lines = divide(wanted * 200, iso * 16);
        if (!choice && lines > SLOW) {
            lines = divide(wanted * 200, most * 16);
            if (lines < SLOW) lines = SLOW;
        }
        if (lines < dial[KZ_SPEED_4000]) lines = dial[KZ_SPEED_4000];
        if (lines > dial[KZ_SPEED_4]) lines = dial[KZ_SPEED_4];
    }
    if (!choice && !endless) {
        iso = divide(wanted * 25, lines * 2);
        iso = iso < least ? least : iso > most ? most : iso;
    }
    still.lines = lines;
    still.time = eighths[speed] ? eighths[speed] : divide(lines * 8 * STILL_CLOCKS, SHUTTER_CLOCKS);
    still.rest = divide((REST_200 * 200 << stops) + iso / 2, iso);
    still.photo = (struct kz_dng){ { lines * STILL_CLOCKS / 100, PIXEL_KHZ * 10 }, (uint16_t)iso, 0,
                                   { 0, KZ_GREEN, 0 }, u->menu.committed[KZ_LOOK], (uint8_t)stops, { .aperture = 0 }, u->menu.committed[KZ_FRAME] };
#ifdef KZ_XE2_COLD
    lens_tells(&still.photo.lens);
#endif
    // What the sensor cannot amplify, the RAW converter has to. A hundredth of a stop is 1 / 144.
    if (still.rest < REST_STILL) {
        for (uint32_t rest = still.rest << 8; rest < REST_STILL << 8; rest += rest / 144) still.photo.boost++;
        still.rest = REST_STILL;
    }
    still.photo.white[0] = (uint16_t)divide(u->look.red * KZ_GREEN, u->look.green);
    still.photo.white[2] = (uint16_t)divide(u->look.blue * KZ_GREEN, u->look.green);
    return true;
}

// Only from the live view that was observed, with nothing under way.
static bool still_may(const struct ui *u, const struct exposure *e)
{
    return !INPUT(4) && !INPUT(0x378) && (INPUT(0x24) & 0x3fff) == KZ_RAW_W && u->look.on && e->on && !e->sending;
}

// What live view has, for later. A frame of another size must not reach what makes its picture.
// One of the two outputs does. Sometimes Fuji leaves the other one running too.
static bool still_pause(void)
{
    still.pictures = 0;
    for (unsigned i = 0; i < 2; i++) still.pictures |= (uint32_t)(PICTURE(i) == PICTURE_RUNS) << i;
    if (!still.pictures) return false;
    for (unsigned i = 0; i < INPUTS; i++) still.input[i] = INPUT(still_input[i]);
    for (unsigned i = 0; i < READERS; i++) still.reader[i] = REG(still_readers[i]);
    still.receiver = CLOCKS(0x24) >> 28 & 7;
    for (unsigned i = 0; i < 2; i++) {
        if (!(still.pictures >> i & 1)) continue;
        PICTURE(i) = 0;
        for (unsigned n = 0; n < 1000 && !(PICTURE(i) & 1); n++) {}
    }
    REG(still_readers[0]) = still.reader[0] & 0xffff0000;
    REG(still_readers[1]) = REG(still_readers[2]) = 0;
    barrier();
    return true;
}

static enum still_failure still_begin(struct ui *u, struct exposure *e)
{
    if (KZ_MAY < MAY_STORE || !still_may(u, e)) return STILL_BUSY;
    for (unsigned i = 0; i < MODE_COUNT; i++)
        if (STILL_TABLE[2 * i] != LIVE_TABLE[2 * i]) return STILL_UNKNOWN;
    if (STILL_TABLE[0] || STILL_TABLE[1] != STILL_MODE || LIVE_TABLE[1] != 0xec ||
        STILL_TABLE[2 * MODE_COUNT - 2] != 0xff) return STILL_UNKNOWN;
    if (shutter.broken && (u->dials.speed == KZ_SPEED_B || u->dials.speed == KZ_SPEED_T)) return STILL_SHUTTER;
    if (!still_exposure(u, e)) return STILL_UNKNOWN;
    const uint8_t *factory = factory_data();
    if (still.mechanical && (!factory || !SHUTTER_IS_OPEN || !SHUTTER_IS_HELD ||
                             !shutter_plan(factory, still.time, &still.curtains))) return STILL_UNKNOWN;
    if (!still_pause()) return STILL_UNKNOWN;
    still.begun = true;
    if (still.mechanical) return still_mechanical(e, u->clock) ? STILL_FINE : STILL_COMMAND;
    uint32_t scans = 1;
    for (uint32_t n = still.lines; n >= STILL_LINES; n -= STILL_LINES) scans++;
    still.frame_ms = divide(scans * STILL_LINES * STILL_CLOCKS, PIXEL_KHZ) + 1;
    return still_mode(e, u->clock, true) ? STILL_FINE : STILL_COMMAND;
}

static bool still_live(struct ui *u, struct exposure *e)
{
    still_disarm();
    return still_mode(e, u->clock, false);
}

// Back to live view, whatever has happened. The motor may only run once the curtains are across.
static bool still_return(struct ui *u, struct exposure *e, uint32_t ms)
{
    bool live = still_live(u, e);
    if (!still.mechanical) return live;
    shutter_release();
    if (shutter.flashing) shutter_flash(shutter.flash + FLASH_MS);
    for (uint32_t began = tick(u->clock); SHUTTER_IS_HELD && !SHUTTER_IS_OPEN && tick(u->clock) - began < 10;) {}
    motor_set(false, false);
    if (!SHUTTER_IS_HELD && !SHUTTER_IS_OPEN) shutter_move(true, tick(u->clock));
    else {
        shutter.broken |= !SHUTTER_IS_OPEN;
        PIN_SET(3, 7, 0);
        shutter.motor = MOTOR_OFF;
        shutter.since = ms;
    }
    return live;
}

static void still_consume(void)
{
    for (unsigned i = READERS; i--;) REG(still_readers[i]) = still.reader[i];
    for (unsigned i = 0; i < 2; i++)
        if (still.pictures >> i & 1) PICTURE(i) = PICTURE_RUNS;
    barrier();
}

// The light in the live picture is measured anew.
static void exposure_again(struct exposure *e, uint32_t ms)
{
    e->row = 0;
    e->next = ms + METER_EVERY;
}

// Kaizen's clock counts frames of so many of the sensor's, from the one that begins now.
static void still_beat(struct clock *c, uint32_t pixels)
{
    uint32_t counts = c->per_ms * pixels;
    still.frame = divide(counts, PIXEL_KHZ);
    still.frame_rest = counts - still.frame * PIXEL_KHZ;
    still.carry = 0;
    still.next_ms = tick(c);
    still.next_part = c->part + c->per_ms / 2;      /* certainly after it has begun */
    still_next(c->per_ms);
}

// The clock for the mechanical shutter's exposure starts, and the first curtain goes.
static void still_open(struct clock *c, uint32_t ms)
{
    INPUT(0x38c) = 0x10002;
    still_beat(c, SHUTTER_LINES * SHUTTER_CLOCKS);
    still_run();
    INPUT(0x388) = 0;
    still.frames = 0;
    still.captured = still.opened = ms;
    still.ends = still.let_go = still.dozes = false;
    shutter.flash = 0;
}

// The second curtain goes in this frame. The one after it reads the sensor.
static void still_close(void)
{
    still_clock(true);
    still_window(SHUTTER_CLOCKS, STILL_LINES);
    still_arm();
}

// How long it was, for the photo's tags: in 1 / 330000 s.
static void still_lasted(void)
{
    uint32_t eighths = still.time ? still.time : still.curtains.base + still.frames * SHUTTER_FRAME;
    still.photo.time[0] = eighths / 800 * SHUTTER_CLOCKS + eighths % 800 * SHUTTER_CLOCKS / 800;
}

// The emulated power switch, off when the pin is low. Kaizen first stores what is waiting.
#define SWITCH_IS_ON (PORT(0) >> 5 & 1)
static bool still_off(uint32_t ms)
{
    if (SWITCH_IS_ON || ms < still.on) still.on = ms;
    return ms - still.on >= 50;
}

// Bulb lasts as long as the button is down, Time until it is pressed again. So does Bulb after the
// self-timer. At most an hour, and not beyond the power switch.
static bool still_ends(const struct ui *u, uint32_t buttons, uint32_t ms)
{
    bool down = buttons & 8;
    if (!down) still.let_go = true;
    return (u->dials.speed == KZ_SPEED_B && u->menu.committed[KZ_DRIVE] < KZ_IN_2_S ? !down : down && still.let_go) ||
           still.battery_end || ms - still.opened > 3600000 || still_off(ms);
}

// Core 1 gets the frame. Live view is back, and the next still can follow.
static void still_taken(const struct ui *u, uint32_t ms)
{
    volatile struct shot *s = &SHOTS->each[still.slot];
    uint8_t date[6];
    for (unsigned i = 0; i < 6; i++) date[i] = STORE->date[i];
    kz_date_add(date, ms / 1000);
    for (unsigned i = 0; i < 6; i++) s->date[i] = date[i];
    s->photo = still.photo;
    s->files = u->views.kept.files;
    s->order = ++SHOTS->serial;
    s->seed = ++SHOTS->taken;
    s->queued = 0;
    s->repaired = s->preview = s->rows = s->coarse = s->bytes = s->number = s->stored = 0;
    barrier();
    s->state = s->files != 1 && looks[s->photo.look].halation ? SHOT_STAGE : SHOT_TAKEN;
}

// True while the still has the buttons.
static bool still_step(struct ui *u, struct exposure *e, uint32_t ms)
{
    static const uint16_t delays[KZ_DRIVE_COUNT] = { [KZ_IN_2_S] = 2000, [KZ_IN_10_S] = 10000 };
    uint32_t buttons = ui_buttons(), delay = delays[u->menu.committed[KZ_DRIVE]], waiting = STORE->erase != STORE->erased ? KZ_ERASING : shot_count();
    if (waiting != still.waiting) {
        still.waiting = waiting;
        u->redraw = true;
    }
    if (STORE->notice) {
        still_notice(u, (enum kz_notice)STORE->notice);
        STORE->notice = 0;
        still.stop_burst = true;
        still.goes_on = false;              /* the card takes no more */
    }
    for (unsigned i = 0; u->views.view == KZ_LIVE && i < SHOT_MOST; i++)
        if (SHOTS->each[i].state == SHOT_STORED) SHOTS->each[i].state = SHOT_NONE;
    // Contacts bounce. A later press stays with Fuji, which takes a photo of its own then.
    if (still.ours) {
        SHUTTER_WAITS = 1 << 10 | 1 << 11;
        if (buttons & 12) still.up = ms;
        else if (ms - still.up > 30) still.ours = false;
    }
    if (still.state == STILL_READY) {
        if (!(buttons & 8)) still.held = still.goes_on = false;
        if (TRACE(19) == 2 || u->views.view != KZ_LIVE || u->menu.mode != KZ_SHOOTING || u->opening || !(buttons & 12))
            return false;
        if (still_off(ms) || still.battery_end) return true;
        still.ours = true;
        still.up = ms;
        if (!(buttons & 8) || (still.held && !still.goes_on)) return true;
        int slot = shot_free();
        // The next one of a burst waits for a place in RAM, and until the live picture has been seen again.
        if (still.goes_on && (slot < 0 || (int32_t)(ms - still.next) < 0)) return true;
        still.held = true;
        still.stop_burst = still.failed = false;
        still.goes_on = false;
        still_notice(u, slot < 0 ? KZ_NOT_TAKEN : KZ_NO_NOTICE);
        if (slot < 0) return true;
        still.slot = (unsigned)slot;
        still.pressed = ms;
        still.state = STILL_COUNTING;
    }
    enum still_failure failed = STILL_FINE;
    if (still.crashed && still.state != STILL_RETURNING) failed = STILL_CRASH;
    still.crashed = false;
    if (!failed) switch (still.state) {
    case STILL_COUNTING:
        /* BACK stops the timer, and so does the power switch */
        if (buttons & 0x40 || still.battery_end || still_off(ms)) {
            still.state = STILL_READY;
            return true;
        }
        if (ms - still.pressed < delay) return true;
        if (finder_moves() || lens_busy() || !exposure_settled(e, ms)) {
            // A lens looks everywhere for the focus before it gives up. Nothing else takes that long.
            if (ms - still.pressed - delay < (lens_busy() ? 10000u : 3000u)) return true;
            // Nothing has moved yet. Never restore an uninitialized still configuration.
            TRACE(21) = STILL_BUSY;
            still.state = STILL_READY;
            still_notice(u, KZ_NOT_TAKEN);
            return true;
        }
        still.captured = ms;
        // Without its shutter, the camera can still take the photos that do not need it.
        still.mechanical = KZ_MAY >= MAY_SHUTTER && !shutter.broken &&
                           (!TRACE(19) || u->dials.speed == KZ_SPEED_B || u->dials.speed == KZ_SPEED_T);
        TRACE(21) = failed = still_begin(u, e);
        if (failed == STILL_BUSY || failed == STILL_UNKNOWN || failed == STILL_SHUTTER) {
            still.state = STILL_READY;      /* nothing has changed yet */
            still_notice(u, KZ_NOT_TAKEN);
            return true;
        }
        still.state = still.mechanical ? STILL_CLOSING : STILL_SETTLING;
        if (still.mechanical && !failed) shutter_move(false, tick(u->clock));
        break;
    case STILL_CLOSING:
        shutter_step(u->clock, ms);
        // The brake transition can wait for the switch and stamp a later time than ms.
        ms = tick(u->clock);
        if ((shutter.motor != MOTOR_BRAKES && shutter.motor != MOTOR_OFF) || ms - shutter.since < SHUTTER_CALM_MS) return true;
        if (shutter.broken) {
            failed = STILL_SHUTTER;
            break;
        }
        still_open(u->clock, ms);
        if (still.curtains.frames == 1) still_curtain(1, still.curtains.second, true);
        still.state = STILL_OPEN;
        if (still.curtains.frames || !still.time) {
            still_clock(false);
            return true;
        }
        still_close();
        still.state = STILL_EXPOSING;
        break;
    case STILL_OPEN:
        shutter_step(u->clock, ms);
        shutter_flash(ms);
        if (!still.time) still.ends |= still_ends(u, buttons, ms);
        if (!still_frame(u->clock)) return true;
        still.frames++;
        if (!still.time && still.ends && !still.curtains.frames) still.curtains.frames = still.frames + 1;
        if (still.frames == still.curtains.frames) {
            still_close();
            still.state = STILL_EXPOSING;
            break;
        }
        if (still.frames + 1 == still.curtains.frames) {
            if (still.dozes && !still_power(e, u->clock, STILL_MODE | 0x20)) failed = STILL_COMMAND;
            still_curtain(1, still.curtains.second, true);
        } else if (still.frames == 1 && (!still.time || still.curtains.frames >= 10)) {
            still.dozes = true;             /* the sensor needs less power while it only collects light */
            if (!still_power(e, u->clock, STILL_MODE | 0x22)) failed = STILL_COMMAND;
        }
        if (!failed && !still.ends && !still.time && ms - still.opened >= (still.seconds + 1u) * 1000) {
            still.seconds++;                /* a frame has just begun: drawing cannot delay the next */
            ui_draw(u);
        }
        if (!failed) return true;
        break;
    case STILL_SETTLING:                    /* two frames without sync follow a change of mode */
        if (ms - still.since < 2 * still.frame_ms) return true;
        still_arm();
        still.state = STILL_EARLY;
        break;
    case STILL_EARLY:                       /* Fuji lets the first good one go too */
    case STILL_EXPOSING:
        if (still.mechanical) {
            shutter_step(u->clock, ms);
            shutter_flash(ms);
        }
        if (STILL_LAST == 0xffff) {
            if (ms - still.since < (still.mechanical ? MECHANICAL_WAIT_MS : 3 * still.frame_ms)) return true;
            failed = STILL_NO_FRAME;
        } else if (still.state == STILL_EARLY) {
            STILL_LAST = 0xffff;
            barrier();
            INPUT(0x350) = 1;               /* seen: the channel waits for this before the next */
            still.state = STILL_EXPOSING;
            break;
        }
        if (still.mechanical) still_lasted();
        if (!still_return(u, e, ms)) failed = STILL_COMMAND;
        still.state = STILL_RETURNING;
        break;
    case STILL_RETURNING:
        if (still.mechanical) shutter_step(u->clock, ms);
        if (still.mechanical && (shutter.motor != MOTOR_OFF || ms - shutter.since <= 2 * FRAME_MS + 1)) return true;
        if (ms - still.since < 2 * FRAME_MS) return true;
        still_consume();
        still.begun = false;
        u->redraw |= still.seconds;
        still.seconds = 0;
        exposure_again(e, ms);
        TRACE(22) = ms - still.pressed;
        if (!still.failed) {
            still_taken(u, still.captured);
            still.goes_on = !still.stop_burst && u->menu.committed[KZ_DRIVE] == KZ_BURST && u->dials.speed != KZ_SPEED_B && u->dials.speed != KZ_SPEED_T;
            still.next = ms + BURST_LIVE_MS;
        }
        still.state = STILL_READY;
        still.ours = true;                  /* until the button is up; nothing hands over */
        still.up = ms;
        return true;
    default:
        return true;
    }
    if (failed) {
        still.failed = true;
        TRACE(21) = failed;
        still_notice(u, KZ_NOT_TAKEN);
        if (still.state != STILL_RETURNING && still.state != STILL_READY) {
            still_return(u, e, ms);
            still.state = STILL_RETURNING;
        }
    }
    still.since = tick(u->clock);
    return true;
}
