// X-E2 4.11 emulator only. One full sensor readout, taken by Kaizen while both
// of Fuji's cores are parked. The order of register writes and the exposure
// steps are those of Fuji's electronic shutter. The lens stays as it is.
#include "../media/dng.h"

enum { STILL_FILE = 0x14000000,             /* RAM that Fuji leaves alone, also for its own photos */
       STILL_LINES = 3374, STILL_CLOCKS = 700, PIXEL_KHZ = 33000,
       MODE_COUNT = 90, STILL_MODE = 0x0c,
       REST_200 = 2899, REST_STILL = 260 /* Fuji's gain at ISO 200 and its most: 4095 / rest */,
       ISO_MOST = 6400 };
#define STILL_RAM(type, offset) ((type *)((STILL_FILE + (offset)) | 0x40000000u))
/* The sensor's modes: 90 pairs of register and value, always the same registers. */
#define STILL_TABLE ((const volatile uint32_t *)0x146f078u)
#define LIVE_TABLE ((const volatile uint32_t *)0x162da6cu)
/* The shutter button's two steps pull lines 10 and 11 of Fuji's core. While Fuji is parked a
 * press waits here and would become a second photo later. Writing ones forgets it. */
#define SHUTTER_WAITS REG(0xfffb30e0)
#define STILL_LAST (*STILL_RAM(volatile uint16_t, KZ_DNG_BYTES - 2))

// TRACE 19 lets the shutter button take these stills. 20 counts the files on
// the card, 21 has the last failure and 22 the time in ms until live view.
enum still_failure { STILL_FINE, STILL_BUSY, STILL_UNKNOWN, STILL_COMMAND, STILL_NO_FRAME, STILL_CARD };

// What live view has and the still changes, then what consumes its frames.
static const uint32_t still_input[] = { 0x54, 0x58, 0x5c, 0x7c, 0x80, 0x84, 0x60, 0x64, 0x68,
                                        0x88, 0x8c, 0x90, 0x0c, 0x10, 0x28, 0x2c, 0x50, 0x78,
                                        /* RAW's window and channel, as Fuji's last photo left them */
                                        0x14, 0x18, 0x354, 0x358, 0x360, 0x35c };
static const uint32_t still_readers[] = { 0xfff18004, 0xfff18884, 0xfff188f8 };
enum { INPUTS = sizeof still_input / 4, WINDOW = INPUTS - 6, READERS = sizeof still_readers / 4 };

static struct {
    enum { STILL_READY, STILL_COUNTING, STILL_SETTLING, STILL_EARLY, STILL_EXPOSING, STILL_RETURNING,
           STILL_DRAWING, STILL_DONE } state;
    uint32_t input[INPUTS], reader[READERS], picture /* bank */;
    uint32_t pressed, since, frame_ms, lines, rest, row;
    uint32_t up;                            /* when the button was last down */
    struct kz_dng photo;
    uint16_t gains[3];
    bool held, ours /* this press, until it is over */;
    uint8_t notice;                         /* enum kz_notice, until the next press of anything */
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

static void still_stop_input(void)
{
    INPUT(0x38c) = 0;
    INPUT(0) &= ~1u;                        /* reset; the bit comes back */
    for (unsigned i = 0; i < 1000 && !(INPUT(0) & 1); i++) {}
}

// Put the sensor and its receiver in another mode, starting from standby.
static bool still_mode(struct exposure *e, struct clock *c, bool still_on)
{
    const volatile uint32_t *table = still_on ? STILL_TABLE : LIVE_TABLE;
    uint8_t mode[MODE_COUNT][2], power[1][2], gain[8][2];
    for (unsigned i = 0; i < MODE_COUNT; i++) {
        uint32_t at = table[2 * i];
        mode[i][0] = (uint8_t)at;
        mode[i][1] = (uint8_t)table[2 * i + 1];
        if (at == 0) mode[i][1] |= 1;       /* standby */
        // The table is for the mechanical shutter. Fuji changes these three
        // for the electronic one, as live view has them.
        if (still_on && at == 1) mode[i][1] = 0x80;
        if (still_on && at == 0x4b) mode[i][1] = 0x65;
        if (still_on && at == 0xf3) mode[i][1] = 0x90;
    }
    uint32_t height = still_on ? STILL_LINES : FRAME, lines = still_on ? still.lines : e->lines;
    uint32_t more = 0;
    if (still_on)
        for (uint32_t n = lines; n >= STILL_LINES; n -= STILL_LINES) more++;
    uint32_t start = height * (more + 1) - lines;
    uint8_t time[5][2] = { { 1, 0x80 }, { 2, (uint8_t)more }, { 3, 0 },
                           { 5, (uint8_t)start }, { 6, (uint8_t)(start >> 8) } };
    for (unsigned i = 0; i < 4; i++) {
        uint32_t code = still_on ? REST_MOST - still.rest :
                        e->rest == e->fuji_rest ? FUJI_GAIN(i) : REST_MOST - e->rest;
        for (unsigned high = 0; high < 2; high++) {
            gain[2 * i + high][0] = (uint8_t)(0x32 + 2 * i + high);
            gain[2 * i + high][1] = (uint8_t)(code >> 8 * high);
        }
    }
    still_stop_input();
    power[0][0] = 0;
    power[0][1] = mode[0][1];
    if (!still_send(e, c, power, 1)) return false;
    INPUT(0x48) = 0;
    INPUT(0x70) = 0;
    INPUT(0x30) = 0;
    INPUT(0x150) = 0;
    INPUT(0x250) = 0;
    for (unsigned i = 0; i < 9; i++) {      /* three copies of columns, rows and field */
        uint32_t was = still.input[i], now = i % 3 == 0 ? STILL_CLOCKS - 1 : STILL_LINES - 1;
        INPUT(still_input[i]) = still_on && i % 3 != 2 ? (was & ~0x3fffu) | now : was;
    }
    if (!still_send(e, c, mode, MODE_COUNT)) return false;
    INPUT(0x50) = still_on ? 0 : still_was(0x50);
    INPUT(0x78) = still_on ? 0 : still_was(0x78);
    if (!still_send(e, c, time, 5) || !still_send(e, c, gain, 8)) return false;
    power[0][1] &= (uint8_t)~1u;
    if (!still_send(e, c, power, 1)) return false;
    INPUT(0x0c) = still_on ? 0x01110000 : still_was(0x0c);
    INPUT(0x88) = still_on ? 0x00170329 : still_was(0x88);
    INPUT(0x8c) = still_on ? 0x000103f9 : still_was(0x8c);
    INPUT(0x10) = still_was(0x10);
    INPUT(0x28) = still_was(0x28);
    INPUT(0x2c) = still_was(0x2c);
    INPUT(0x38c) = still_on ? 0x10002 : 0x10003;    /* events. Reads mix in what is waiting */
    INPUT(0x4c) = 1;
    INPUT(0x48) = 1;
    barrier();
    return true;
}

static void still_arm(void)
{
    INPUT(0x38c) = 0x10003;
    INPUT(0x14) = KZ_RAW_W - 1;
    INPUT(0x18) = KZ_RAW_TOP << 16 | (KZ_RAW_H - 1);
    INPUT(0x28) = KZ_RAW_W / 2 - 1;
    INPUT(0x2c) = KZ_RAW_TOP + KZ_RAW_H - 2;
    INPUT(0x10) = 0x02020100;
    INPUT(0x354) = 0x300000;                /* 16 bits a sample, no interrupt */
    INPUT(0x358) = STILL_FILE + KZ_DNG_RAW;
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
    enum { SLOW = 784 /* longer only without more gain */ };
    unsigned speed = u->dials.speed, choice = u->menu.committed[KZ_ISO];
    uint32_t iso = choice ? 100u << choice : 200, lines = dial[speed < KZ_SPEED_COUNT ? speed : 0];
    if (!lines && speed != KZ_SPEED_A) return false;                    /* B and T */
    // One second at ISO 200 is LIGHT_SECOND, or 47143 lines. In 1/16 of a line:
    uint32_t wanted = divide(divide(e->lines * 16 * REST_MOST, e->rest) * 241, 90);
    if (speed == KZ_SPEED_A) {
        lines = divide(wanted * 200, iso * 16);
        if (!choice && lines > SLOW) {
            lines = divide(wanted * 200, ISO_MOST * 16);
            if (lines < SLOW) lines = SLOW;
        }
        if (lines < dial[KZ_SPEED_4000]) lines = dial[KZ_SPEED_4000];
        if (lines > dial[KZ_SPEED_4]) lines = dial[KZ_SPEED_4];
    }
    if (!choice) {
        iso = divide(wanted * 25, lines * 2);
        iso = iso < 200 ? 200 : iso > ISO_MOST ? ISO_MOST : iso;
    }
    still.lines = lines;
    still.rest = divide(REST_200 * 200 + iso / 2, iso);
    still.photo = (struct kz_dng){ { lines * STILL_CLOCKS / 100, PIXEL_KHZ * 10 }, (uint16_t)iso, 0,
                                   { 0, KZ_GREEN, 0 }, u->menu.committed[KZ_LOOK] };
    // What the sensor cannot amplify, the RAW converter has to. A hundredth of a stop is 1 / 144.
    if (still.rest < REST_STILL) {
        for (uint32_t rest = still.rest << 8; rest < REST_STILL << 8; rest += rest / 144) still.photo.boost++;
        still.rest = REST_STILL;
    }
    still.photo.white[0] = (uint16_t)divide(u->look.red * KZ_GREEN, u->look.green);
    still.photo.white[2] = (uint16_t)divide(u->look.blue * KZ_GREEN, u->look.green);
    kz_dng_gains(&still.photo, still.gains);
    return true;
}

static enum still_failure still_begin(struct ui *u, struct exposure *e)
{
    // Only from the live view that was observed, with nothing under way.
    if (INPUT(4) || INPUT(0x378) || (INPUT(0x24) & 0x3fff) != KZ_RAW_W || !u->look.on || !e->on || e->sending)
        return STILL_BUSY;
    for (unsigned i = 0; i < MODE_COUNT; i++)
        if (STILL_TABLE[2 * i] != LIVE_TABLE[2 * i]) return STILL_UNKNOWN;
    if (STILL_TABLE[0] || STILL_TABLE[1] != STILL_MODE || LIVE_TABLE[1] != 0xec ||
        STILL_TABLE[2 * MODE_COUNT - 2] != 0xff) return STILL_UNKNOWN;
    // Running, one of the two reads 0x10001. Stopped, it reads 1.
    bool other = REG(0xfff13000) == 0x10001;
    still.picture = other ? 0xfff13000 : 0xfff12000;
    if (REG(still.picture) != 0x10001 || (other && REG(0xfff12000) == 0x10001) || !still_exposure(u, e)) return STILL_UNKNOWN;
    for (unsigned i = 0; i < INPUTS; i++) still.input[i] = INPUT(still_input[i]);
    for (unsigned i = 0; i < READERS; i++) still.reader[i] = REG(still_readers[i]);
    // A frame of another size must not reach what makes the live picture.
    REG(still.picture) = 0;
    for (unsigned i = 0; i < 1000 && !(REG(still.picture) & 1); i++) {}
    REG(still_readers[0]) = still.reader[0] & 0xffff0000;
    REG(still_readers[1]) = REG(still_readers[2]) = 0;
    barrier();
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

static void still_consume(void)
{
    for (unsigned i = READERS; i--;) REG(still_readers[i]) = still.reader[i];
    REG(still.picture) = 0x10001;
    barrier();
}

static void still_row(unsigned y)
{
    unsigned top = KZ_CROP_Y + 6 * y;
    const volatile uint16_t *in = STILL_RAM(const volatile uint16_t, KZ_DNG_RAW) + top * KZ_RAW_W + KZ_CROP_X;
    uint8_t *out = STILL_RAM(uint8_t, KZ_DNG_HEADER) + y * KZ_PREVIEW_W * 3;
    unsigned look = still.photo.look;
    for (unsigned x = 0; x < KZ_PREVIEW_W; x++, in += 6) {
        int rgb[3];
        kz_xtrans_cell(in, KZ_RAW_W, KZ_RAW_TOP + top, KZ_CROP_X, still.gains, rgb);
        uint32_t pixel = look_pixel(&looks[look], LOOK_CURVES[look], rgb);
        for (unsigned j = 0; j < 3; j++) *out++ = (uint8_t)(pixel >> 8 * j);
    }
}

// True while the still has the buttons. A finished file is in STILL_DONE.
static bool still_step(struct ui *u, struct exposure *e, uint32_t ms)
{
    static const uint16_t delays[KZ_TIMER_COUNT] = { 0, 2000, 10000 };
    uint32_t buttons = ui_buttons();
    // Contacts bounce. A later press stays with Fuji, which takes a photo of its own then.
    if (still.ours) {
        SHUTTER_WAITS = 1 << 10 | 1 << 11;
        if (buttons & 12) still.up = ms;
        else if (ms - still.up > 30) still.ours = false;
    }
    if (still.state == STILL_READY) {
        if (!(buttons & 8)) still.held = false;
        if (!TRACE(19) || u->views.view != KZ_LIVE || u->menu.mode != KZ_SHOOTING || u->opening ||
            u->dials.speed == KZ_SPEED_B || u->dials.speed == KZ_SPEED_T || !(buttons & 12))
            return false;
        still.ours = true;
        still.up = ms;
        if (!(buttons & 8) || still.held) return true;
        still.held = true;
        still.pressed = ms;
        still.state = STILL_COUNTING;
        still_notice(u, KZ_NO_NOTICE);
    }
    enum still_failure failed = STILL_FINE;
    switch (still.state) {
    case STILL_COUNTING:
        if (buttons & 0x40) {               /* BACK stops the timer */
            still.state = STILL_READY;
            return true;
        }
        if (ms - still.pressed < delays[u->menu.committed[KZ_TIMER]] || !exposure_settled(e, ms)) return true;
        TRACE(21) = failed = still_begin(u, e);
        if (failed == STILL_BUSY || failed == STILL_UNKNOWN) {
            still.state = STILL_READY;      /* nothing has changed yet */
            still_notice(u, KZ_NOT_TAKEN);
            return true;
        }
        still.state = STILL_SETTLING;
        break;
    case STILL_SETTLING:                    /* two frames without sync follow a change of mode */
        if (ms - still.since < 2 * still.frame_ms) return true;
        still_arm();
        still.state = STILL_EARLY;
        break;
    case STILL_EARLY:                       /* Fuji lets the first good one go too */
    case STILL_EXPOSING:
        if (STILL_LAST == 0xffff) {
            if (ms - still.since < 3 * still.frame_ms) return true;
            failed = STILL_NO_FRAME;
        } else if (still.state == STILL_EARLY) {
            STILL_LAST = 0xffff;
            barrier();
            INPUT(0x350) = 1;               /* seen: the channel waits for this before the next */
            still.state = STILL_EXPOSING;
            break;
        }
        if (!still_live(u, e)) failed = STILL_COMMAND;
        still.state = STILL_RETURNING;
        still.row = failed ? KZ_PREVIEW_H : 0;
        break;
    case STILL_RETURNING:
        if (ms - still.since < 2 * FRAME_MS) return true;
        still_consume();
        e->row = e->sum = 0;
        e->next = ms + METER_EVERY;
        TRACE(22) = ms - still.pressed;
        still.state = STILL_DRAWING;
        break;
    case STILL_DRAWING:
        if (still.row < KZ_PREVIEW_H) {
            still_row(still.row++);
            return true;
        }
        if (TRACE(21)) {
            still.state = STILL_READY;
            still.ours = true;              /* nothing hands over, so forget later presses too */
            return true;
        }
        kz_dng_header(STILL_RAM(uint8_t, 0), &still.photo);
        barrier();
        still.state = STILL_DONE;
        return true;
    default:
        return true;
    }
    if (failed) {
        TRACE(21) = failed;
        still_notice(u, KZ_NOT_TAKEN);
        if (failed == STILL_COMMAND && still.state == STILL_SETTLING) {
            still_live(u, e);
            still.state = STILL_RETURNING;
            still.row = KZ_PREVIEW_H;
        }
    }
    still.since = ms;
    return true;
}

static void fuji_delay(uint32_t ticks);
static volatile uint32_t still_removed;
static void still_remove_done(uint32_t status) { still_removed = 1 + status; }

// In Kaizen's task, with Fuji running. Fuji's own numbering names the file, so
// both kinds of photo share one sequence. The wait variants return when the
// storage task is done.
static void still_store(void)
{
    void (*discard)(void (*)(uint32_t), const char *) = (void (*)(void (*)(uint32_t), const char *))0x9a4bcc;
    uint32_t (*name)(char *, const char *, const char *) = (uint32_t (*)(char *, const char *, const char *))0x997e54;
    uint32_t (*open)(const char *, uint32_t) = (uint32_t (*)(const char *, uint32_t))0x9a48d4;
    uint32_t (*write)(uint32_t, uint32_t, const void *) = (uint32_t (*)(uint32_t, uint32_t, const void *))0x9a49e4;
    uint32_t (*close)(uint32_t, uint32_t, uint32_t) = (uint32_t (*)(uint32_t, uint32_t, uint32_t))0x9a4a44;
    void (*calendar)(uint8_t *) = (void (*)(uint8_t *))0x951f98;
    char path[48] = { 0 }, date[19];
    uint8_t now[16] = { 0 };
    static const uint8_t place[6] = { 2, 5, 8, 11, 14, 17 };
    calendar(now);                          /* year, month, day, hour, minute, second */
    for (unsigned i = 0; i < 19; i++) date[i] = "2000:00:00 00:00:00"[i];
    for (unsigned i = 0; i < 6; i++) {
        uint32_t tens = divide(now[i], 10);
        date[place[i]] = (char)('0' + tens);
        date[place[i] + 1] = (char)('0' + now[i] - 10 * tens);
    }
    kz_dng_date(STILL_RAM(uint8_t, 0), date);
    barrier();
    uint32_t file = 0, written = 0;
    if (!name(path, 0, 0)) {
        unsigned end = 0;
        while (path[end]) end++;
        for (unsigned i = 0; i < 5; i++) path[end + i] = ".DNG"[i];
        file = open(path, 1);
    }
    if (file) {
        written = write(file, KZ_DNG_BYTES, (const void *)STILL_FILE);
        if (close(file, 0, 0)) written = 0;
        // A full card keeps the name without its data. Only this call's own file goes.
        if (written != KZ_DNG_BYTES) {
            still_removed = 0;
            discard(still_remove_done, path);
            for (unsigned i = 0; i < 300 && !still_removed; i++) fuji_delay(1);
        }
    }
    if (written == KZ_DNG_BYTES) TRACE(20)++;
    else {
        TRACE(21) = STILL_CARD;
        still.notice = KZ_NOT_SAVED;
    }
    still.state = STILL_READY;
}
