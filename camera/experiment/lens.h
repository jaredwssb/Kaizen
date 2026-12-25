// X-E2 4.11 emulator only. A lens with contacts, for a Kaizen that runs alone: its supplies, the serial
// link to it, its iris, and focus by the live picture. Pins, registers, order and waits are
// those of Fuji's software. Without such a lens nothing here changes what Kaizen does.
//
// The live picture always has the aperture of the photo. The lens's own ring says which, or leaves it to
// Kaizen at A. Focus is looked for with the shutter button at S and C, and is the ring's at M.
#include "../xe2/lens.h"
#include "../focus.h"

#define WIRE(o) REG(0xfff84080u + (o))
#define CHANNEL(n, o) REG(0xfff02000u + (n) * 0x40u + (o))      /* copies between it and RAM */
#define CHANNEL_USERS REG(0xfff98500u)
#define LENS_IS_ON (!(PORT(0) >> 4 & 1))
#define LENS_IS_READY (PORT(0) >> 7 & 1)
enum { LENS_KEEPS = 0x3000000 /* RAM that cold_tables is done with */, LENS_SENDS = LENS_KEEPS + LENS_BLOCKS_MOST * LENS_BLOCK,
       LENS_HEARS = LENS_SENDS + 0x1000, LENS_NOTE = LENS_HEARS + 0x1000,
       LENS_GONE_MS = 50, LENS_POLL_MS = 40, LENS_TRIES = 3, LENS_QUEUE = 8, BYTE = 16 /* 5.3 us, in counts of the clock */,
       PICTURE_WAITS = 0x80800100 /* no picture has that as its last two points */ };

static struct {
    enum { LENS_OFF, LENS_SUPPLIED, LENS_WAKES, LENS_TALKS } power;
    enum { WIRE_FREE, WIRE_SPEAKS, WIRE_CONFIRMS, WIRE_BLOCKS } wire;
    uint32_t since, due, began, ended;  // ms and, for `ended`, counts of the clock
    bool running, fell /* the ready line */;
    uint32_t sent, heard;
    uint8_t shown /* of the search: its state */, messages, tries, step, queued, zoom, code /* the aperture it was told */, ring;
    bool owed, counts, known, opened /* the iris has been told once */;
    unsigned blocks, block, width;
    uint32_t to;
    struct { uint16_t about, content; } queue[LENS_QUEUE];
    uint16_t motor;                     // the one that the lens expects to move
    enum { LENS_RESTS, LENS_FOCUSES, LENS_CLOSES } moves;
    bool stops;
    uint32_t moved, polled, closed;
    int at, was, to_go, told;           // the place of the focus: as the lens said last, and before; where it is to be; and where it was sent
    uint32_t at_when, was_when, asked;  // counts of the clock
    int more;                           // light that the iris lets in now, in parts of a stop, less than before
    uint32_t light;                     // for the live picture once the iris has moved
    bool pressed;                       // this press of the shutter button has been seen
    bool other;                         // the live picture gets another size, for the LCD or the viewfinder
    struct { uint32_t sharp, when, since; enum { PICTURE_NONE, PICTURE_COMES, PICTURE_THERE, PICTURE_PLACED } is; } picture;
    struct lens is;
} lens;
static struct focus focus;

static uint32_t lens_clock(void)
{
    uint32_t ms = tick(&now);
    return ms * PER_MS + now.part;
}

static void lens_say(unsigned about, unsigned content)
{
    if (lens.queued == LENS_QUEUE) return;
    lens.queue[lens.queued].about = (uint16_t)about;
    lens.queue[lens.queued++].content = (uint16_t)content;
}

static void lens_dark(struct ui *u)
{
    static const struct set pins[] = {
        { 0x04, 0x800000 }, { 0x80, 0x40000000 }, { 0x0c, 0xc0000000 }, { 0x84, 0x10000000 }, { 0x90, 0x3000000 }, { 0x80, 0x10001000 },
        { 0x344, 0x1000000 }, { 0x350, 0x30000 },
    }, more[] = { { 0x340, 0x1000100 }, { 0x344, 0x40000 }, { 0x34c, 0x300000 }, { 0x340, 0x40004 }, { 0x344, 0x200000 }, { 0x34c, 0xc000000 } };
    if (lens.power == LENS_TALKS) WIRE(0) = 0x40;
    SET(0xfff89000, pins);
    PINS(0x358) &= ~0x30000u;
    SET(0xfff89000, more);
    PINS(0x358) &= ~0xc00u;
    PINS(0x340) = 0x200020;
    PIN_SET(2, 15, 0);
    uint8_t tries = lens.tries;
    memset(&lens, 0, sizeof lens);
    lens.tries = tries;
    lens.since = tick(&now);
    focus.state = FOCUS_OVER;
    if (still.notice == KZ_IN_FOCUS || still.notice == KZ_NOT_IN_FOCUS) still_notice(u, KZ_NO_NOTICE);
    if (u->dials.aperture) {
        u->dials.aperture = u->turning.aperture = 0;
        u->redraw = true;
    }
}

// It did not do what it should. It loses its supplies, and gets another chance.
static void lens_fails(struct ui *u, unsigned why)
{
    TRACE(28) = 0xf0000000 | why;
    lens.tries++;
    lens_dark(u);
}

static void wire_open(void)
{
    static const struct set set[] = {
        { 8, 0 }, { 0, 0x40 }, { 4, 8 }, { 8, 0x10000000 }, { 8, 0 }, { 0xc, 1 }, { 0xc, 0x10 }, { 0xc, 0x100 }, { 0xc, 0x200 },
        { 0xc, 0x1000 }, { 0xc, 0x2000 }, { 0x10, 1 }, { 0x14, 1 }, { 0, 0xc0 },
    };
    SET(0xfff84080, set);
}

// So many bytes in both directions at once.
static void wire_run(uint32_t bytes)
{
    static const struct set set[] = {
        { 0, 0x40 }, { 0xc, 0x3311 }, { 0x20, 0x400 }, { 0x20, 0x400 }, { 8, 0x1000000 }, { 8, 0x9000000 }, { 8, 0x9010000 }, { 8, 0x9090000 },
    };
    static const uint32_t how[2] = { 0x0320016a, 0x02100163 }, user[2] = { 0x90000, 0x8000000 };
    static const uint8_t rest[] = { 0xc, 0x10, 0x14, 0x30, 0x34 };
    uint32_t ends[2][2] = { { PAST_CACHE(LENS_SENDS), 0xfff8409c }, { 0xfff84098, PAST_CACHE(LENS_HEARS) } };
    SET(0xfff84080, set);
    for (unsigned i = 0; i < 2; i++) {
        CHANNEL_USERS |= user[i];
        CHANNEL(2 + i, 0x2c) = how[i];
        CHANNEL(2 + i, 0) = ends[i][0];
        CHANNEL(2 + i, 4) = ends[i][1];
        CHANNEL(2 + i, 8) = bytes;
        for (unsigned k = 0; k < sizeof rest; k++) CHANNEL(2 + i, rest[k]) = 0;
    }
    barrier();
    for (unsigned i = 0; i < 2; i++) {
        (void)CHANNEL(2 + i, 0x24);
        CHANNEL(2 + i, 0x28) = 8;
        CHANNEL(2 + i, 0x28) = 1;
    }
    WIRE(0) = 0xc0;
    lens.running = true;
    lens.began = tick(&now);
    lens.ended = lens_clock() + bytes * BYTE;
}
static bool wire_done(void)
{
    static const struct set set[] = { { 8, 0x8090000 }, { 8, 0x90000 }, { 8, 0x80000 }, { 8, 0 } };
    if (!(CHANNEL(3, 0x24) & 0x40)) return false;
    SET(0xfff84080, set);
    lens.running = false;
    return true;
}

static void wire_word(uint32_t word)
{
    REG(PAST_CACHE(LENS_SENDS)) = __builtin_bswap32(word);
    wire_run(4);
}
static void wire_speak(uint32_t word)
{
    lens.wire = WIRE_SPEAKS;
    lens.sent = word;
    if (lens_about(word) == LENS_FOCUS_AT) lens.asked = lens_clock();
    wire_word(word);
}
// Asks for the block after the next one with each.
static void wire_block(void)
{
    volatile uint8_t *out = (volatile uint8_t *)PAST_CACHE(LENS_SENDS);
    uint32_t next = lens.block > lens.blocks - 1 ? 0xff00 : lens.block == lens.blocks - 1 ? 0xffff : lens.block + 1;
    if (!lens.block)
        for (unsigned i = 2; i < lens.width + 2; i++) out[i] = 0;
    out[0] = (uint8_t)(next >> 8);
    out[1] = (uint8_t)next;
    out[lens.width + 2] = 0x5a;
    wire_run(lens.width + 3);
}

static void lens_blocks(unsigned count, unsigned width, uint32_t to)
{
    lens.blocks = count;
    lens.width = width;
    lens.block = 0;
    lens.to = PAST_CACHE(to);
    lens.wire = WIRE_BLOCKS;
}

static bool lens_place(void)
{
    if (!lens_read((const volatile uint8_t *)PAST_CACHE(LENS_KEEPS), lens.blocks, lens.zoom, &lens.is)) return false;
    if (lens.is.scan < 200 || lens.is.scan > 0x7000) lens.is.scan = lens.is.near - lens.is.infinity;
    return true;
}

// How sharp the middle of the live picture is: the differences between points beside and above each other.
static uint32_t picture_sharp(const struct exposure *e)
{
    enum { X = 240, Y = 160, WIDE = 240, HIGH = 160, MOST = 171 };
    uint32_t above[MOST], sum = 0;
    unsigned words = WIDE / 2 * live.scale >> 6;
    for (unsigned y = 0; y < HIGH; y += 2) {
        const volatile uint32_t *row = (const volatile uint32_t *)(e->picture + LIVE_POINT(X, Y + y));
        uint32_t line = 0;
        int last = 0;
        for (unsigned x = 0; x < words; x++) {
            uint32_t two = row[x];
            int left = (int)(two & 255), right = (int)(two >> 8 & 255), step = left - last, next = right - left;
            if (x) line += (uint32_t)(step * step);
            line += (uint32_t)(next * next);
            if (y) {
                step = left - (int)(above[x] & 255);
                next = right - (int)(above[x] >> 8 & 255);
                line += (uint32_t)(step * step + next * next);
            }
            above[x] = two;
            last = right;
        }
        sum += line >> 4;
    }
    return sum;
}

// The hardware writes one picture over the other. The last two points of one change when the next is whole.
static void picture_step(const struct exposure *e, uint32_t ms)
{
    enum { LATE = 120 };
    volatile uint32_t *end = (volatile uint32_t *)(uintptr_t)(e->picture + (live.scale > 64 ? 682 : 480) * live.line - 4);
    if (lens.picture.is == PICTURE_COMES && *end == PICTURE_WAITS && ms - lens.picture.since < LATE) return;
    if (lens.picture.is == PICTURE_COMES) {
        lens.picture.when = lens_clock();
        lens.picture.sharp = picture_sharp(e);
        lens.picture.is = PICTURE_THERE;
    } else if (lens.picture.is == PICTURE_NONE) lens.picture.is = PICTURE_COMES;
    else return;
    *end = PICTURE_WAITS;
    lens.picture.since = ms;
}

// Where the lens was in the middle of that picture's exposure.
static void focus_places(void)
{
    uint32_t light = (exposure.lines / 2 + FRAME / 2) * 64;     // counts, for lines of 21.4 us, since then
    int32_t after = (int32_t)(lens.picture.when - light - lens.was_when) >> 4, between = (int32_t)(lens.at_when - lens.was_when) >> 4;
    int way = lens.at - lens.was, at = lens.at;
    if (between > 0 && after < between)
        at = after <= 0 ? lens.was : lens.was + (way < 0 ? -(int)divide((uint32_t)(-way * after), (uint32_t)between) : (int)divide((uint32_t)(way * after), (uint32_t)between));
    focus_picture(&focus, at, lens.picture.sharp);
    lens.picture.is = PICTURE_COMES;
}

// The camera's switch beside the lens. It shares its voltage with the Play button.
enum focus_mode { FOCUS_ONCE, FOCUS_FOLLOWS, FOCUS_BY_HAND };
static enum focus_mode focus_mode(void)
{
    uint32_t level = VOLTAGE(6);
    return level >= 733 ? FOCUS_BY_HAND : level > 390 ? FOCUS_ONCE : FOCUS_FOLLOWS;
}

// The ring, in steps or for how fast it turns. A lens takes a second for its whole way at the second speed.
static void lens_turns(int steps, int speed)
{
    static const uint8_t share[5] = { 0, 200, 64, 20, 8 };     // of the way in 40 ms
    int way = lens.is.near - lens.is.infinity, some = steps * (way >= 2000 ? 2 : 1);
    if (speed) {
        some = (int)divide((uint32_t)way, share[speed < 0 ? -speed : speed]);
        some = speed < 0 ? -some - 1 : some + 1;
    }
    if (focus_mode() != FOCUS_BY_HAND || !some) return;
    int to = lens.to_go + some;
    lens.to_go = to < lens.is.infinity ? lens.is.infinity : to > lens.is.near ? lens.is.near : to;
}

static void lens_answers(unsigned about, unsigned content)
{
    switch (about) {
    case LENS_RECORD: case LENS_MORE: lens_blocks(1, 128, LENS_NOTE + (about == LENS_MORE ? 128 : 0)); break;
    case LENS_DATA: lens_blocks(content && content <= LENS_BLOCKS_MOST ? content : 1, LENS_BLOCK, LENS_KEEPS); break;
    case LENS_STATUS:
        if (!lens.known) break;
        if (content & LENS_RING_TURNED) lens_say(LENS_RING, 0);
        if (content & LENS_ZOOMED) lens_say(LENS_ZOOM_AT, 1);
        if (!lens.counts) lens_turns(0, lens_ring_speed(content));
        else if (content & LENS_FOCUS_TURNED) lens_say(LENS_FOCUS_STEPS, 0);
        break;
    case LENS_FOCUS_STEPS: lens_turns(-(int16_t)content, 0); break;
    case LENS_RING: lens.ring = content <= LENS_CODES ? (uint8_t)content : 0; break;
    case LENS_ZOOM_AT:
        lens.zoom = content >> 8 & 0x7f;
        if (lens.known) lens_place();
        break;
    case LENS_FOCUS_AT:
        lens.was = lens.at;
        lens.was_when = lens.at_when;
        lens.at = (int16_t)content;
        lens.at_when = lens.asked;
        if (lens.stops && !lens.moves) {
            lens.to_go = lens.told = lens.at;
            lens.stops = false;
        }
        if (lens.picture.is == PICTURE_PLACED) focus_places();
        break;
    default: break;
    }
}

// One step of the link. False while something is on its way, or the lens needs its pause.
static bool wire_step(struct ui *u)
{
    enum { MESSAGE_MS = 4, BLOCK_MS = 30, PAUSE = PER_MS / 2 };
    const volatile uint8_t *in = (const volatile uint8_t *)PAST_CACHE(LENS_HEARS);
    if (lens.running) {
        if (!wire_done()) {
            if (tick(&now) - lens.began > (lens.wire == WIRE_BLOCKS ? BLOCK_MS : MESSAGE_MS)) lens_fails(u, 1);
            return false;
        }
        uint32_t word = __builtin_bswap32(REG(PAST_CACHE(LENS_HEARS)));
        if (lens.wire == WIRE_BLOCKS) {
            uint8_t sum = 0;
            uint32_t number = word >> 16;
            for (unsigned i = 0; i < lens.width + 2; i++) sum = (uint8_t)(sum + in[i]);
            if (sum != in[lens.width + 2] || number != (lens.block < lens.blocks ? lens.block : 0xffff)) {
                lens_fails(u, 2);
                return false;
            }
            if (number != 0xffff)
                for (unsigned i = 0; i < lens.width; i++) ((volatile uint8_t *)lens.to)[i] = in[2 + i];
            lens.to += lens.width;
            if (lens.block++ == lens.blocks) lens.wire = WIRE_FREE;
        } else {
            unsigned about = lens_about(word);
            if (!lens_valid(word) || (lens.wire == WIRE_CONFIRMS && (!(word & LENS_CONFIRMS) || about != lens_about(lens.sent)))) {
                lens_fails(u, 3);
                return false;
            }
            if (lens.wire == WIRE_SPEAKS) {
                lens.heard = word;
                lens.wire = WIRE_CONFIRMS;
            } else {
                lens.wire = WIRE_FREE;
                lens.messages += lens.sent != 0;
                lens.owed = lens.sent;
                if (lens.heard) lens_answers(lens_about(lens.heard), lens.heard >> 16);
            }
        }
    }
    if ((int32_t)(lens_clock() - lens.ended) < PAUSE) return false;
    if (lens.wire == WIRE_CONFIRMS) wire_word(lens_confirm(lens.sent, lens.messages, lens.heard));
    else if (lens.wire == WIRE_BLOCKS) wire_block();
    return lens.wire == WIRE_FREE;
}

// Its supplies, and what it is asked first. Fuji's software has the same order.
static bool lens_wakes(struct ui *u, uint32_t ms)
{
    static const struct set pins[] = {
        { 0x80, 0x80008000 }, { 0x0c, 0xc0004000 }, { 0x80, 0x10001000 }, { 0x90, 0x3000000 }, { 0x84, 0x10001000 },
        { 0x350, 0x30001 }, { 0x344, 0x1000100 }, { 0x34c, 0x300010 }, { 0x344, 0x40004 }, { 0x34c, 0xc000400 }, { 0x344, 0x200000 },
    };
    if (!LENS_IS_ON) {
        if (lens.power != LENS_OFF) lens_dark(u);
        lens.tries = 0;
        lens.since = ms;
        return false;
    }
    switch (lens.power) {
    case LENS_OFF:
        if (lens.tries >= LENS_TRIES || ms - lens.since < LENS_GONE_MS) return false;
        PIN_SET(2, 14, 1);
        PINS(0x358) = (PINS(0x358) & ~0x30c00u) | 0x10400;
        lens.power = LENS_SUPPLIED;
        lens.since = ms;
        return false;
    case LENS_SUPPLIED:
        if (ms - lens.since <= 20) return false;
        if (!LENS_IS_READY || (PORT(13) & 0x124) != 0x120) {    /* an adapter, which only has the contact */
            lens.tries = LENS_TRIES;
            lens_fails(u, 4);
            return false;
        }
        SET(0xfff89000, pins);
        lens.power = LENS_WAKES;
        lens.since = ms;
        return false;
    case LENS_WAKES:
        lens.fell |= !LENS_IS_READY;
        if (!(lens.fell && LENS_IS_READY) && ms - lens.since < 550) return false;
        wire_open();
        PINS(0x358) &= ~0xc00u;
        PINS(0x358) &= ~0x30000u;
        lens.ended = lens_clock();
        lens.power = LENS_TALKS;
        return false;
    default: return true;
    }
}

// While the camera starts, the lens gets its first supply. The rest needs somebody who looks at its ready
// line, and the RAM that is in use for something else until then.
static void lens_early(void)
{
    if (KZ_MAY < MAY_LENS) return;
    lens.since = tick(&now) - LENS_GONE_MS;
    lens_wakes(&ui, tick(&now));
}

static void lens_start(struct ui *u)
{
    static const uint16_t first[][2] = {
        { LENS_CALM, 0 }, { 0, 0 }, { LENS_CAMERA, 0xb801 }, { LENS_RECORD, 0 }, { 0, 0 }, { LENS_CAMERA, 0xb801 }, { LENS_MORE, 0 }, { 0, 0 },
        { LENS_STATUS, 0 }, { 0, 0 }, { LENS_RING, 0 }, { 0, 0 }, { LENS_DATA, 6 }, { 0, 0 }, { 0xa8, 2 }, { LENS_CALM, 0 }, { 0, 0 },
        { 0x3f, 0 }, { LENS_ZOOM_AT, 1 }, { LENS_FOCUS_AT, 1 }, { LENS_IRIS_AT, 1 }, { 0x27, 0 }, { 0, 0 }, { 0x26, 0 }, { 0, 0 },
    };
    enum { COUNT = sizeof first / sizeof *first };
    if (lens.step < COUNT) {
        lens_say(first[lens.step][0], first[lens.step][1]);
        lens.step++;
        return;
    }
    lens.counts = lens_counts((const volatile uint8_t *)PAST_CACHE(LENS_NOTE));
    if (!lens_place()) {
        lens.tries = LENS_TRIES;
        lens_fails(u, 5);
        return;
    }
    lens.known = true;
    lens.told = lens.at;
    lens.to_go = lens.is.infinity;
}


static void lens_motor(unsigned which)
{
    if (lens.motor != which) lens_say(LENS_MOTOR, which);
    lens.motor = (uint16_t)which;
}

// The ready line is low while something moves. Its fall can be too short to be seen.
static void lens_moves(int what, uint32_t ms)
{
    lens.moves = what;
    lens.moved = ms;
    lens.fell = false;
}
static void lens_goes(int to, int speed, unsigned how, uint32_t ms)
{
    lens_motor(LENS_FOCUS_MOTOR);
    lens_say(LENS_FOCUS_SPEED, speed ? (unsigned)speed : LENS_FASTEST);
    lens_say(LENS_FOCUS_HOW, how);
    lens_say(LENS_FOCUS_TO, (uint16_t)to);
    lens.to_go = lens.told = to;
    lens_moves(LENS_FOCUSES, ms);
}
static void lens_stops(uint32_t ms)
{
    if (lens.stops) return;
    lens_say(LENS_FOCUS_STOP, 0);
    lens.stops = true;
    lens.moved = ms;
    lens.fell = false;
}

// The widest that is at least this F-number, or the smallest there is.
static int lens_code(unsigned f)
{
    int code = lens.is.first;
    while (code < lens.is.last && lens.is.f[code] < f) code++;
    return code;
}

// The aperture for a photo, in 1/256 of a step of the ring. At A it follows the light. With a chosen speed it does so as
// far as it can before the ISO rises. With an automatic one, both share what is more than 1/60 s needs.
static int lens_wants(const struct ui *u, const struct exposure *e)
{
    enum { STEP = 256, SHORTEST_TO_60 = 6 };
    int first = lens.is.first * STEP, last = lens.is.last * STEP, code;
    unsigned speed = u->dials.speed;
    if (lens.ring) code = (lens.ring - 1) * STEP;
    else if (speed == KZ_SPEED_B || speed == KZ_SPEED_T) code = lens_code(800) * STEP;
    else if (!e->need) code = lens.opened ? lens.code * STEP : first;
    else {
        uint32_t least, most;
        ui_light(u, &least, &most);             // with the shortest time, and the longest or the only one
        int more = (meter_log(least) - meter_log(e->need)) * 3 * STEP / METER_STOP + lens.code * STEP;
        if (speed == KZ_SPEED_A) {
            int slow = more + SHORTEST_TO_60 * 3 * STEP, small = lens_code(1100) * STEP;
            code = slow > first ? first + (slow - first) / 2 : first;
            if (code > small) code = small;
            if (code < more) code = more;       // even the shortest time is too long
        } else code = more;
    }
    return code < first ? first : code > last ? last : code;
}

// Moves the iris if it is to be elsewhere. A small difference is left, or it would never rest.
static bool lens_closes(const struct ui *u, struct exposure *e, uint32_t ms)
{
    enum { STEP = 256, SMALL = 200, EVERY = 300 };
    int wants = lens_wants(u, e), off = wants - lens.code * STEP, code = (wants + STEP / 2) / STEP;
    if (lens.opened && (still.ours || still.state != STILL_READY || (!lens.ring && ((off < SMALL && off > -SMALL) || ms - lens.closed < EVERY))))
        return false;
    if (lens.opened && code == lens.code) return false;
    lens_motor(LENS_IRIS_MOTOR);
    lens_say(LENS_IRIS_HOW, 0);
    lens_say(LENS_IRIS_TO, 0x7000 | (unsigned)code << 6);
    lens.more = lens.opened ? (code - lens.code) * METER_STOP / 3 : 0;
    lens.code = (uint8_t)code;
    lens.opened = true;
    lens.closed = ms;
    exposure_again(e, ms + EVERY);              // the pictures in between say nothing
    lens_moves(LENS_CLOSES, ms);
    return true;
}

// The live picture gets as much light as before, if the exposure can do that.
static void lens_closed(struct ui *u, struct exposure *e, uint32_t ms)
{
    if (e->on && lens.more) {
        lens.light = e->need ? e->need : exposure_light(e);
        if (lens.light < 1u << 23) lens.light = meter_times(lens.light, lens.more);
        if (e->need) e->need = lens.light;
    }
    lens.more = 0;
    exposure_again(e, ms);
    u->dials.aperture = u->turning.aperture = lens.is.f[lens.code];
    u->redraw = true;
}

// The shutter button starts the search for the focus and ends it. The photo waits for the lens, but not for a good result.
static bool lens_busy(void)
{
    if (KZ_MAY < MAY_LENS) return false;
    if (!lens.known) return LENS_IS_ON && lens.tries < LENS_TRIES;      // it still starts
    return !lens.pressed || focus.state != FOCUS_OVER || lens.moves || lens.light || lens.queued;
}
static void focus_starts(void)
{
    focus_begin(&focus, lens.at, lens.is.infinity, lens.is.near, lens.is.scan);
    lens.picture.is = PICTURE_NONE;
}
static void focus_follow(struct ui *u, const struct exposure *e, uint32_t ms)
{
    enum { AGAIN = 500 };
    static uint32_t over;
    bool pressed = still.ours || still.state == STILL_COUNTING, looks = focus.state != FOCUS_OVER;
    enum focus_mode mode = focus_mode();
    if (pressed && !lens.pressed) {
        lens.pressed = true;
        if (mode != FOCUS_BY_HAND) focus_starts();
    } else if (!pressed && lens.pressed) {
        lens.pressed = false;
        focus.state = FOCUS_OVER;
        focus.go.now = false;
        if (lens.moves == LENS_FOCUSES) lens_stops(ms);
        if (still.notice == KZ_IN_FOCUS || still.notice == KZ_NOT_IN_FOCUS) still_notice(u, KZ_NO_NOTICE);
    } else if (pressed && lens.other && !finder_moves()) {      // what it has seen until now cannot be compared
        still_notice(u, KZ_NO_NOTICE);
        if (mode != FOCUS_BY_HAND) focus_starts();
        looks = true;
    } else if (pressed && !looks && lens.shown != FOCUS_OVER) {
        over = ms;
        if (still.state == STILL_READY) still_notice(u, focus.found ? KZ_IN_FOCUS : KZ_NOT_IN_FOCUS);
    } else if (pressed && !looks && mode == FOCUS_FOLLOWS) {
        if (lens.picture.is == PICTURE_THERE) {
            lens.picture.is = PICTURE_COMES;
            if (focus.found ? focus_lost(&focus, lens.picture.sharp) : ms - over > AGAIN) {
                still_notice(u, KZ_NO_NOTICE);
                focus_starts();
            }
        }
        looks = true;
    }
    lens.other = finder_moves();
    lens.shown = (uint8_t)focus.state;
    if (looks) picture_step(e, ms);
    if (pressed && u->redraw && still.state == STILL_READY) ui_draw(u);
}

static void lens_decides(struct ui *u, struct exposure *e, uint32_t ms)
{
    enum { MOST_MS = 3000, SHORT_MS = 12 };
    if (lens.picture.is == PICTURE_THERE && focus.state != FOCUS_OVER) {
        lens.picture.is = PICTURE_PLACED;
        lens_say(LENS_FOCUS_AT, 1);
        return;
    }
    if (lens.moves) {
        lens.fell |= !LENS_IS_READY;
        if (!LENS_IS_READY || (!lens.fell && ms - lens.moved < SHORT_MS)) {
            if (ms - lens.moved > MOST_MS) lens_fails(u, 6);
            else if (lens.moves == LENS_FOCUSES && focus.go.now) lens_stops(ms);
            return;
        }
        int moved = lens.moves;
        lens.moves = LENS_RESTS;
        if (moved == LENS_CLOSES) lens_closed(u, e, ms);
        else {
            lens_say(LENS_FOCUS_AT, 1);
            if (!lens.stops) focus_rests(&focus);
            return;
        }
    }
    if (focus.go.now) {
        focus.go.now = false;
        lens_goes(focus.go.to, focus.go.speed, focus.go.looks ? LENS_SCANS : LENS_GOES, ms);
        return;
    }
    if (focus.state != FOCUS_OVER || still.state > STILL_COUNTING || lens_closes(u, e, ms)) return;
    if (lens.to_go != lens.told) lens_goes(lens.to_go, 0, focus_mode() == FOCUS_BY_HAND ? LENS_BY_HAND : LENS_GOES, ms);
    else if (ms - lens.polled >= LENS_POLL_MS) {
        lens.polled = ms;
        lens_say(LENS_STATUS, 0);
    }
}

// The next message, or none, which only asks for the answer. False with nothing left.
static bool wire_next(void)
{
    if (lens.queued) {
        unsigned about = lens.queue[0].about, content = lens.queue[0].content;
        for (unsigned i = 1; i < lens.queued; i++) lens.queue[i - 1] = lens.queue[i];
        lens.queued--;
        lens.moved = tick(&now);                /* the last one starts it */
        wire_speak(about ? lens_word(about, content, false) : 0);
    } else if (lens.owed) wire_speak(0);
    else return false;
    return true;
}

// Before the camera switches off. Fuji's software tells it so in the same words, and waits for the answer.
static void lens_leaves(struct ui *u)
{
    enum { MOST = 100 };
    if (lens.known) {
        lens.queued = 0;
        if (lens.moves == LENS_FOCUSES) lens_say(LENS_FOCUS_STOP, 0);
        lens_say(LENS_MOTOR, LENS_NO_MOTOR);
        lens_say(LENS_LEAVES, 1);
        lens_say(LENS_CALM, 0);
        for (uint32_t began = tick(&now); lens.power == LENS_TALKS && tick(&now) - began < MOST;)
            if (wire_step(u) && !wire_next() && LENS_IS_READY) break;
    }
    if (lens.power != LENS_OFF) lens_dark(u);
}

// What a photo says about it.
static void lens_tells(struct kz_glass *to)
{
    const struct lens *is = &lens.is;
    if (!lens.known || !lens.opened) return;
    *to = (struct kz_glass){ is->f[lens.code], is->focal, is->shortest, is->longest, { is->bright[0], is->bright[1] }, "" };
    for (unsigned i = 0; i < sizeof to->name; i++) to->name[i] = is->name[i];
}

static void lens_step(struct ui *u, struct exposure *e, uint32_t ms)
{
    if (KZ_MAY < MAY_LENS) return;
    if (lens.light && exposure_settled(e, ms)) {
        exposure_give(e, lens.light, ms);
        exposure_again(e, ms);
        lens.light = 0;
    }
    if (lens.known && still.state <= STILL_COUNTING) focus_follow(u, e, ms);
    if (!lens_wakes(u, ms) || !wire_step(u)) return;
    if (!lens.queued && !lens.owed) {
        if (!lens.known) lens_start(u);
        else lens_decides(u, e, ms);
    }
    wire_next();
}
