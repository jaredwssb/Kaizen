// X-E2 4.11 emulator only. The viewfinder of a Kaizen that runs alone: an OLED of 1024x768 behind the
// eyepiece, and beside it a sensor that notices an eye. Whoever looks into it gets the live picture
// there, 1024x682 at the top. Kaizen's 720x480 are placed so that the line of values is below it, and Setup,
// the grid and what else covers the live picture in the middle. The LCD sleeps meanwhile.
//
// Registers, order and waits are those of Fuji's software. What differs from one viewfinder to the next
// comes from the factory data.
#define FINDER(o) REG(0xfff6b000u + (o))        /* sends the picture to it, as LCD does to the LCD */
#define FINDER_TIMING(o) REG(0xfff6a000u + (o))
#define WIRES(o) REG(0xfff85000u + (o))         /* the two wires to the sensor for the eye */
#define EYE_CALLS (!(PORT(0) >> 8 & 1))         /* the sensor has seen a change */
enum { FINDER_W = 1024, FINDER_H = 768, FINDER_PHOTO = 0x6400000 /* free RAM for one */, FINDER_PLACES = 11 /* in each direction */,
       FINDER_KEEPS = 0xf59, LCD_KEEPS = 0xf58, KEEP_EVERY = 500, FRAME_60 = 17,
       EYE = 0x44, EYE_EVERY = 100, EYE_THERE = 0x11a0, WIRES_DONE = 1 << 5 /* line 101 */ };
static const struct serial finder_panel = { 1, 11, 1, 0x60, 0x18 };

static struct {
    uint32_t due, kept;
    uint8_t step, place;                        /* 0: at rest; where the picture is, of 121 places */
    bool on, photo, detail;                     /* or on its way there; it shows one of Review's, at 100 % */
    struct { uint32_t due; bool works, called, asked, near; } eye;
} finder;

static bool finder_on(void) { return finder.on; }
static bool finder_moves(void) { return finder.step; }
static bool finder_shows(void) { return finder.photo; }

// One word to its panel for each register: at the start with the picture's place not set, then
// again and again in case the panel has forgotten something, and before it loses its supply.
enum finder_when { FINDER_STARTS, FINDER_RUNS, FINDER_ENDS };
static void finder_write(struct clock *c, unsigned at, unsigned value)
{
    serial_send(c, &finder_panel, &(uint16_t){ (uint16_t)(at << 8 | (value & 0xff)) }, 1);
}

// An OLED keeps a trace of what it shows for long. So the picture has another place each time.
static void finder_places(const uint8_t *f, uint8_t place[4])
{
    enum { ACROSS = 0xf62, HIGH, FROM, TO };
    int x = finder.place, y = 0;
    for (; x >= FINDER_PLACES; x -= FINDER_PLACES) y++;
    if (y & 1) x = FINDER_PLACES - 1 - x;
    x -= FINDER_PLACES / 2;
    y -= FINDER_PLACES / 2;
    uint32_t from = (uint32_t)(f[FROM] + y), to = (uint32_t)((f[TO] | (f[HIGH] & 0x30) << 4) + y);
    place[0] = (uint8_t)(f[ACROSS] - x);
    place[1] = (uint8_t)((from & 0x300) >> 6 | (to & 0x300) >> 4 | (f[HIGH] & 3));
    place[2] = (uint8_t)from;
    place[3] = (uint8_t)to;
}

static void finder_words(struct clock *c, const uint8_t *f, enum finder_when when)
{
    enum { START = 0xf5b, SHOW, HIDE = 0xefb };
    // Where the factory data has registers 1 to 0x35, after 0xe00.
    static const uint8_t words[] = {
        0xfc, 0xfd, 0xfe, 0, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1b, 0x1d, 0x62,
        0x21, 0x5f, 0x25, 0x60, 0x61, 0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c,
        0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
    };
    enum { LIGHT = 0xf04 /* the middle of eleven */, LAST = sizeof words };
    uint8_t place[4];
    finder_places(f, place);
    if (when != FINDER_RUNS) finder_write(c, 0, f[when == FINDER_STARTS ? START : HIDE]);
    for (unsigned at = 1; at <= LAST; at++) {
        unsigned index = words[at - 1], value = f[index >= 0xf0 ? 0xe00 + index : index ? 0xf00 + index : LIGHT];
        if (when != FINDER_STARTS && (at == 0x16 || at == 0x18 || at == 0x1a || at == 0x1b))
            value = place[at < 0x1a ? (at - 0x16) / 2 : at - 0x18];
        finder_write(c, at, value);
    }
    if (when != FINDER_ENDS) finder_write(c, 0, f[SHOW]);
}

// 28 pins between it and the rest of the board, and back. Fuji's order.
static void finder_pins(bool on)
{
    static const uint8_t first[] = { 0, 2, 1 };
    if (on) {
        for (unsigned i = 0; i < 3; i++) PIN_USE(9, first[i], PIN_SPECIAL);
        PIN_SET(9, 3, 1);
        for (unsigned pin = 4; pin < 12; pin++) PIN_USE(9, pin, PIN_SPECIAL);
        for (unsigned pin = 0; pin < 16; pin++) PIN_USE(10, pin, PIN_SPECIAL);
        return;
    }
    for (unsigned again = 0; again < 2; again++) {
        for (unsigned pin = 4; pin < 12; pin++) PIN_SET(9, pin, 0);
        for (unsigned pin = 0; pin < 16; pin++) PIN_SET(10, pin, 0);
        for (unsigned pin = 4; !again && pin < 12; pin++) PIN_USE(9, pin, PIN_PLAIN);
        for (unsigned pin = 0; !again && pin < 16; pin++) PIN_USE(10, pin, PIN_PLAIN);
    }
    PIN_SET(9, 3, 0);
}

static void finder_output(void)
{
    static const struct set timing[] = {
        { 0x08, 0x11ab0086 }, { 0x0c, 0x2090028 }, { 0x10, 0x11e7003f }, { 0x14, 0x61f001d }, { 0x18, 0x5c }, { 0x1c, 0x38 },
        { 0x20, 0x1d061f }, { 0x2c, 0x2fb }, { 0x34, 0 }, { 0x38, 0xf0000 }, { 0x00, 0x10110 }, { 0x04, 0x2570671 },
    }, layers[] = {
        { 0x0c, 0x333 }, { 0x10, 0x3ff02ff }, { 0x14, 0x3ff02ff }, { 0xd4, 0x10001000 }, { 0xe8, 0x80 }, { 0x3c, 0x27f01df },
        { 0x8c, 0x3ff02ff }, { 0x84, 1 }, { 0xe4, 0x80 }, { 0xa4, 0x2cf01df }, { 0xb4, OVERLAY }, { 0xf0, 0x10001000 }, { 0x00, 0xb010106 },
    };
    SET(0xfff6a000, timing);
    FINDER(0) = 0x10000;
    FINDER(0) = 0;
    FINDER(0) = 0x10000;
    FINDER_TIMING(0) = 0x110;
    FINDER(0) = 0x10000;
    FINDER(0) = 0;
    FINDER(0) = 0x10000;
    FINDER_TIMING(0x34) = 0x15580000;
    output_clear(0xfff6b000);
    SET(0xfff6b000, layers);
}

// Black, and then no output, once its frame is over. The other one gets the clock for the pixels.
static void output_dark(uint32_t output)
{
    REG(output) = 0xb010106;
    REG(output + 0x90) = 0;
}
static void output_stop(uint32_t output, uint32_t timing)
{
    static const uint8_t layers[] = { 0x40, 0x90, 0x34, 0x84 };
    REG(timing + 0x34) = 0;
    REG(output) = 0xb010106;
    REG(output + 0x108) = 0;
    for (unsigned i = 0; i < sizeof layers; i++) REG(output + layers[i]) = 0;
    REG(output) = 0x10000;
    REG(output) = 0;
    REG(output) = 0xb010106;
}
static void output_clocks(bool to_finder)
{
    clocks_off(0x2c, to_finder ? 0x800u : 0x200u);
    clocks_change(0x24, 0xf00, to_finder ? 0x600 : 0x100);
    clocks_change(0x24, 7u << 16, to_finder ? 6u << 16 : 0);
    clocks_on(0x2c, to_finder ? 0x200 : 0x800);
}

// A picture of w x h pixels at `from` in the middle of the screen or at its top, without Kaizen's.
static void finder_picture(uint32_t from, uint32_t line, uint32_t w, uint32_t h, bool top)
{
    uint32_t at = (FINDER_W - w) / 2 << 16 | (top ? 0 : (FINDER_H - h) / 2), size = (w - 1) << 16 | (h - 1);
    FINDER(0x1c) = FINDER(0x24) = at;
    FINDER(0x20) = FINDER(0x28) = size;
    FINDER(0x2c) = from;
    FINDER(0x30) = line - w;
}

// Change the visible window only. Metering, focus and thumbnails keep the full feed.
static void finder_frame(const struct ui *u)
{
    if (finder.step || u->views.view != KZ_LIVE) return;
    unsigned w = finder.on ? FINDER_W : W, h = finder.on ? 682 : H;
    unsigned base = finder.on ? 0xfff6b000 : 0xfff6e000;
    struct kz_frame f = kz_frame(u->menu.selected[KZ_FRAME]);
    unsigned x = ((w - (w * f.w + KZ_PHOTO_W / 2) / KZ_PHOTO_W + 2) / 4) * 2;
    unsigned y = (h - (h * f.h + KZ_PHOTO_H / 2) / KZ_PHOTO_H) / 2;
    unsigned size = (w - 2 * x - 1) << 16 | (h - 2 * y - 1);
    if (REG(base + 0x20) == size) return;
    REG(base + 0x1c) = REG(base + 0x24) = x << 16 | y;
    REG(base + 0x20) = REG(base + 0x28) = size;
    REG(base + 0x2c) = LIVE_PICTURE + 2 * (y * w + x);
    REG(base + 0x30) = 2 * x;
    barrier();
}

// Extend the live overlay upward for the prism without moving the shooting line.
#ifdef KZ_PRISM
enum { FINDER_EXTRA = 16 };
#else
enum { FINDER_EXTRA = 0 };
#endif
enum { FINDER_OVERLAY = OVERLAY - FINDER_EXTRA * W * 4 };

// The live picture and the line below it, or what covers it. While a photo is on its way, what was
// there stays.
static void finder_place(const struct ui *u)
{
    bool covered = u->views.view != KZ_LIVE;
    if (!finder.on || finder.step) return;
    finder.photo = false;
    finder_picture(LIVE_PICTURE, FINDER_W, FINDER_W, 682, true);
    finder_frame(u);
    unsigned extra = covered ? 0 : FINDER_EXTRA;
#ifdef KZ_PRISM
    FINDER(0xb4) = covered ? OVERLAY : FINDER_OVERLAY;
    FINDER(0xa4) = (W - 1) << 16 | (H + extra - 1);
#endif
    FINDER(0x94) = (FINDER_W - W) / 2 << 16 | (covered ? (FINDER_H - H) / 2 : FINDER_H - H - extra);
    FINDER(0) = covered ? 0xb010106 : 0xb010107;
    FINDER(0x90) = 1;
    barrier();
}

static void finder_waits(void)
{
    if (!finder.on || finder.step) return;
    finder.photo = false;
    FINDER(0x90) = 0;
}

// Review shows a photo as large as it can be here. The output reads it where it is, in RAM.
static bool finder_photo(const struct ui *u, bool detail)
{
    uint32_t from = whole.place, line = whole.w, plan[3];
    struct kz_image fit = { .w = FINDER_W, .h = FINDER_H };
    if (finder.step) return false;
    if (detail) {
        if (whole.w < fit.w) fit.w = (uint16_t)whole.w;
        if (whole.h < fit.h) fit.h = (uint16_t)whole.h;
        from += ((whole.h - fit.h) / 2 * line + ((whole.w - fit.w) / 2 & ~1u)) * 2;
    } else {
        fit = kz_fit(fit, whole.w, whole.h);
        if (!fit.h || !fit.w || (fit.w & 15) || whole.w * scaler_lines(whole.h, fit.h) * 2 > WHOLE_SMALL ||
            !scaler_plan(whole.w, scaler_lines(whole.h, fit.h), fit.w, scaler_blocks(fit.h), plan)) return false;
        from = FINDER_PHOTO;
        line = FINDER_W;
        if (!processor_shrink(whole.place, whole.w, whole.w, whole.h, from, line, fit.w, fit.h, u->clock->per_ms)) return false;
    }
    FINDER(0x90) = 0;
    finder_picture(from, line, fit.w, fit.h, false);
    FINDER(0) = 0xb010107;
    barrier();
    finder.detail = detail;
    return finder.photo = true;
}
// The RAM of a photo at 100 % is about to be used for the next one.
static void finder_forgets(void)
{
    if (finder.on && !finder.step && finder.detail) output_dark(0xfff6b000);
    finder.detail = false;
}

// One step from the LCD to the viewfinder, or back. Returns how many ms the next one has to wait, or 0
// when it was the last.
static uint32_t finder_goes(struct clock *c, const uint8_t *f, unsigned step)
{
    switch (step) {
    case 1:
        LCD_LIGHT(0);
        output_dark(0xfff6e000);
        panel_write(c, 1, f[LCD_SLEEPS]);
        return LCD_CALM_MS;
    case 2:
        PIN_SET(12, 2, 0);
        output_stop(0xfff6e000, 0xfff6d000);
        return FRAME_60 + 3;
    case 3:
        TIMING(0) = 0x110;
        output_clocks(true);
        finder_output();
        finder_pins(true);
        return 5;
    case 4: PIN_SET(3, 11, 1); return 5;
    case 5: PIN_SET(3, 12, 1); return 5;
    case 6:
        PIN_SET(4, 4, 1);
        if (++finder.place >= FINDER_PLACES * FINDER_PLACES) finder.place = 0;
        finder_words(c, f, FINDER_STARTS);
        return 5 + 3 * FRAME_60;
    case 7: {
        uint8_t place[4];
        finder_places(f, place);
        for (unsigned i = 0; i < 4; i++) finder_write(c, i < 2 ? 0x16 + 2 * i : 0x18 + i, place[i]);
        return FRAME_60;
    }
    default: return 0;
    }
}
enum { FINDER_IS_OFF = 7 };
static uint32_t finder_leaves(struct clock *c, const uint8_t *f, unsigned step)
{
    enum { WAKES_LCD = FINDER_IS_OFF + 1, LCD_SETTLES = 123 };
    uint32_t wait;
    switch (step) {
    case 1:
        output_dark(0xfff6b000);
        finder_words(c, f, FINDER_ENDS);
        return 3;
    case 2: PIN_SET(4, 4, 0); return 5;
    case 3: PIN_SET(3, 12, 0); return 5;
    case 4: PIN_SET(3, 11, 0); return 1;
    case 5: finder_pins(false); return 4;
    case 6:
        for (unsigned pin = 3; pin--;) PIN_SET(9, pin, 0);
        for (unsigned pin = 3; pin--;) PIN_USE(9, pin, PIN_PLAIN);
        output_stop(0xfff6b000, 0xfff6a000);
        return FRAME_60 + 3;
    case FINDER_IS_OFF:
        FINDER_TIMING(0) = 0x110;
        output_clocks(false);
        lcd_output(f);
        return 1;
    default:
        if (step > WAKES_LCD + 4) return 0;
        if ((wait = lcd_wake(c, f, step - WAKES_LCD))) return wait;
        LCD(0x90) = 1;
        LCD(0) = 0xb010107;
        return LCD_SETTLES;
    }
}

// A message to or from the sensor for the eye. The state is 0 until the end of each byte, which also
// pulls a line of core 0. Kaizen has no use for that, but in the emulator the line has to be on.
static bool wires_done(struct clock *c)
{
    for (uint32_t began = tick(c); !WIRES(0x18);)
        if (tick(c) - began > 2) return false;
    return true;
}
static bool wires(struct clock *c, uint8_t *bytes, unsigned count, bool read)
{
    enum { STARTS = 0x19, SENDS = 2, READS = 0xc, GOES_ON = 4, NEXT = 0x20, STARTED = 1, TAKEN = 4 };
    REG(0xfffb308c) = WIRES_DONE;
    WIRES(0x10) = (WIRES(0x10) & ~0xbu) | 1;
    WIRES(0) = 1;
    for (uint32_t began = tick(c); !(WIRES(0) & 1) && tick(c) - began < 2;) {}
    WIRES(8) |= STARTS;
    bool ok = wires_done(c) && WIRES(0x18) & STARTED;
    if (ok) {
        WIRES(8) |= SENDS;
        WIRES(4) = EYE << 1 | read;
        ok = wires_done(c) && (WIRES(0x18) & 0xc) == (read ? 4 : 0xc);
    }
    if (ok && read) WIRES(8) |= READS;
    for (unsigned i = 0; ok && i < count; i++) {
        if (!read) WIRES(4) = bytes[i];
        else {
            if (i + 1 == count) WIRES(8) &= ~(uint32_t)GOES_ON;
            WIRES(8) |= NEXT;
        }
        ok = wires_done(c) && (read || WIRES(0x18) & TAKEN);
        if (read) bytes[i] = (uint8_t)WIRES(4);
    }
    WIRES(8) |= 1;
    wires_done(c);
    WIRES(0) = 0;
    for (uint32_t began = tick(c); WIRES(0) & 1 && tick(c) - began < 2;) {}
    REG(0xfffb30ac) = REG(0xfffb30ec) = WIRES_DONE;
    return ok;
}

// It says so when the light that comes back to it goes over a limit, which is lower for an eye that
// is there already. Fuji's software first supposes a change, sets the limit for that, and looks.
static bool eye_write(struct clock *c, const uint8_t *f, unsigned at, unsigned from)
{
    return wires(c, (uint8_t[]){ (uint8_t)at, f[0x1100 + from] }, 2, false);
}
static bool eye_look(struct clock *c, const uint8_t *f)
{
    enum { STRENGTH = 1, LIMIT, PACE, RUNS, CALLS = 6 };
    enum { NEAR = 0xa3, AWAY, GOES = 0xac, STOPS, FREE, HOLD };     /* in the factory data */
    uint8_t seen[2];
    if (!finder.eye.works) {
        finder.eye.asked = finder.eye.called = false;
        return eye_write(c, f, STRENGTH, 0xa2) && eye_write(c, f, LIMIT, AWAY) && eye_write(c, f, PACE, 0xa9) && eye_write(c, f, RUNS, GOES);
    }
    if (finder.eye.called && !EYE_CALLS) return true;
    finder.eye.called = true;
    bool asked = finder.eye.asked = !finder.eye.asked;
    if (!eye_write(c, f, LIMIT, asked ? NEAR : AWAY) || !eye_write(c, f, CALLS, HOLD) || !wires(c, seen, 2, true)) return false;
    bool near = finder.eye.near = seen[1] & 1;
    if (near != asked) {
        finder.eye.asked = false;
        if (!eye_write(c, f, LIMIT, near ? NEAR : AWAY) || !eye_write(c, f, RUNS, STOPS) || !eye_write(c, f, RUNS, GOES)) return false;
    }
    return eye_write(c, f, CALLS, FREE);
}

// With every turn of the main loop, but not while a photo is taken. TRACE 27: 0 the LCD, 1 on the way,
// 2 the viewfinder.
static void finder_step(struct ui *u, struct exposure *e, uint32_t ms)
{
    const uint8_t *f = factory_data();
    if (!f || still.state > STILL_COUNTING) return;
    if (finder.step) {
        if ((int32_t)(ms - finder.due) < 0) return;
        uint32_t wait = (finder.on ? finder_goes : finder_leaves)(u->clock, f, finder.step++);
        finder.due = tick(u->clock) + wait + 1;
        if (wait) return;
        finder.step = 0;
        finder.kept = ms;
        if (!finder.on) { finder_frame(u); LCD_LIGHT(1); }
        else if (u->views.view != KZ_PHOTO && u->views.view != KZ_DETAIL) finder_place(u);
        TRACE(27) = finder.on ? 2 : 0;
        return;
    }
    if (f[EYE_THERE] && (int32_t)(ms - finder.eye.due) >= 0) {
        finder.eye.works = eye_look(u->clock, f);
        if (!finder.eye.works) finder.eye.near = false;
        finder.eye.due = ms + EYE_EVERY;
    }
    if (finder.eye.near != finder.on && !u->opening) {
        finder.on = finder.eye.near;
        finder.step = 1;
        finder.due = ms;
        TRACE(27) = 1;
        live_output(finder.on);
        exposure_again(e, ms);                  /* what looks at the live picture waits for whole ones */
        balance_row = 0;
        balance_next = ms + METER_EVERY;
        if (u->views.view != KZ_LIVE) u->redraw = true;
    } else if (ms - finder.kept >= KEEP_EVERY) {
        finder.kept = ms;
        if (finder.on && f[FINDER_KEEPS]) finder_words(u->clock, f, FINDER_RUNS);
        if (!finder.on && f[LCD_KEEPS]) lcd_words(u->clock, f);
    }
}

// The camera is about to be switched off, or is not after all. Dark at once, whatever was on its way.
static void finder_dark(struct ui *u)
{
    for (uint32_t began = tick(u->clock); finder.step && tick(u->clock) - began < 500;)
        finder_step(u, &exposure, tick(u->clock));
    if (finder.on) output_dark(0xfff6b000);
}
// True if it was on.
static bool finder_off(struct clock *c)
{
    const uint8_t *f = factory_data();
    if (!finder.on || !f) return false;
    for (unsigned step = 1; step < FINDER_IS_OFF; step++) power_wait(c, finder_leaves(c, f, step));
    return true;
}
