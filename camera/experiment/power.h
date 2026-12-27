// X-E2 4.11 emulator only. Kaizen switches the camera off itself. The screen goes dark at once. Then
// comes what Fuji's software does, in its order and with its waits: ultrasound shakes the dust off
// the sensor, the sensor and the LCD lose their supplies, and the power controller turns off the rest.
#define SERIAL(port, o) REG(0xfff84000u + (port) * 0x40u + (o))
#define LCD(o) REG(0xfff6e000u + (o))           /* sends the picture to the panel */
#define POWER_HOLD REG(0xfff88084)              /* bit 0 keeps the supply on */
#define LCD_LIGHT(on) PIN_SET(3, 15, on)
#define PIN_DRIVE(port, pin, on) (REG(0xfff89004u + (port) * 0x40u) = 0x10000u << (pin) | (uint32_t)(on) << (pin))
#define PIN_REST(port, pin, on) (REG(0xfff89008u + (port) * 0x40u) = 0x10000u << (pin) | (uint32_t)(on) << (pin))
enum { DUST_MOST = 0x9ac2, DUST_LEAST = 0x9ac6, DUST_STEP = 0x9ac9, DUST_LINES = 0x9acb, DUST_TIMES = 0x9acd /* factory data */,
       LCD_SLEEPS = 0xee8, LCD_CALM_MS = 90,
       NOTE = 0x50, NOTE_BYTES = 16, NOTE_RUNNING = 6, NOTE_MARK = 14 /* the controller's registers */ };

struct serial { uint8_t port, pin_port, pin; uint32_t mode, speed; };
static const struct serial shoe = { 0, 11, 2, 0x40, 0x30 } /* a flash on it */, panel = { 1, 11, 3, 0x20060, 0x20 },
                           light = { 1, 12, 3, 0x60, 0x30004 }, controller = { 1, 12, 3, 0x60, 6 };

static void power_wait(struct clock *c, uint32_t ms)
{
    for (uint32_t began = tick(c); tick(c) - began <= ms;) {}
}

// One selection of a device, with one or two words. Returns the last answer.
static uint32_t serial_send(struct clock *c, const struct serial *s, const uint16_t *words, unsigned count)
{
    enum { ON = 0x80, BUSY = 1, SENT = 0x200, EMPTY = 1 << 28 };
    uint32_t answer = 0, began = tick(c);
    CLOCKS(0x10) = 0;                           /* its clocks, which Fuji stops in between */
    clocks_on(0x30, 4);
    SERIAL(s->port, 0) = s->mode;
    SERIAL(s->port, 4) = s->speed;
    SERIAL(s->port, 8) = EMPTY;
    SERIAL(s->port, 8) = 0;
    SERIAL(s->port, 0x10) = SERIAL(s->port, 0x14) = 1;
    PIN_SET(s->pin_port, s->pin, 0);
    SERIAL(s->port, 0) = s->mode | ON;
    for (unsigned i = 0; i < count; i++) {
        SERIAL(s->port, 0xc) = 0x3311;          /* forgets the word before */
        SERIAL(s->port, 0x1c) = words[i];
        while (!(SERIAL(s->port, 0xc) & SENT) && tick(c) - began < 5) {}
        if (SERIAL(s->port, 0x10) & 0x1f) answer = SERIAL(s->port, 0x18);
    }
    SERIAL(s->port, 0) = s->mode;
    while (SERIAL(s->port, 0) & BUSY && tick(c) - began < 5) {}
    PIN_SET(s->pin_port, s->pin, 1);
    return answer;
}

static uint8_t controller_read(struct clock *c, unsigned at)
{
    return (uint8_t)serial_send(c, &controller, &(uint16_t){ (uint16_t)(at << 8) }, 1);
}

// The power controller counts the seconds since 2000, in the camera's local time.
static bool controller_date(struct clock *c, volatile uint8_t *date)
{
    enum { SECONDS = 0x41, TRIES = 5 };
    uint8_t d[6] = { 0, 1, 1, 0, 0, 0 };
    uint32_t seconds, low, tries = 0;
    do {
        seconds = low = controller_read(c, SECONDS);
        for (unsigned i = 1; i < 4; i++) seconds |= (uint32_t)controller_read(c, SECONDS + i) << 8 * i;
    } while (controller_read(c, SECONDS) != low && ++tries < TRIES);
    if (tries == TRIES || seconds < c->ms / 1000 || seconds == UINT32_MAX) return false;
    kz_date_add(d, seconds - c->ms / 1000);
    for (unsigned i = 0; i < 6; i++) date[i] = d[i];
    return true;
}

static void serial_write(struct clock *c, const struct serial *s, unsigned at, unsigned value)
{
    serial_send(c, s, &(uint16_t){ (uint16_t)(0x8000 | at << 8 | value) }, 1);
}

// The controller keeps sixteen bytes for Fuji's next start. They add up to 0, and one bit says that
// the camera did not switch off properly. Fuji sets it at each start and clears it here.
static void power_note(struct clock *c)
{
    uint8_t note[NOTE_BYTES], sum = 0;
    for (unsigned i = 0; i < NOTE_BYTES; i++) sum = (uint8_t)(sum + (note[i] = controller_read(c, NOTE + i)));
    if (sum || note[NOTE_MARK] != 0xaa || !(note[NOTE_RUNNING] & 1)) return;
    serial_write(c, &controller, NOTE + NOTE_RUNNING, note[NOTE_RUNNING] - 1u);
    serial_write(c, &controller, NOTE + NOTE_BYTES - 1, (note[NOTE_BYTES - 1] + 1u) & 0xff);
}

// The switch is on again, for more than a bounce of its contact.
static bool switch_back(struct clock *c, uint32_t *off)
{
    if (!SWITCH_IS_ON) *off = tick(c);
    return tick(c) - *off > 20;
}

// The receiver's line clock drives the ultrasound. It goes from about 37 to 63 kHz, twice, a step
// for each short frame, as the factory data says. False if the switch is on again.
static bool dust_off(struct clock *c, const uint8_t *factory)
{
#define DUST(at) (factory[at] | (uint32_t)factory[(at) + 1] << 8)
#define DUST_LINE(n) ((((n) + 1) / 2 - 1) << 16 | ((n) - 1))
    uint32_t most = DUST(DUST_MOST), least = DUST(DUST_LEAST), step = factory[DUST_STEP], lines = factory[DUST_LINES],
             times = factory[DUST_TIMES], n = most - step, off = tick(c);
    if (least < 200 || most > 2000 || n < least || !step || lines < 10 || !times || times > 4) return true;
    INPUT(0x388) = 0;
    INPUT(0x38c) = 0x10002;
    INPUT(0x50) = 0;
    INPUT(0x78) = 0;
    for (unsigned i = 0; i < 9; i++)            /* three copies of columns, rows and field */
        INPUT(still_input[i]) = i % 3 == 2 ? 7 : i % 3 ? (i < 6 ? 0x80010000 : 0x10000) | (lines - 1) : DUST_LINE(n);
    still_beat(c, lines * n);
    still_run();
    PIN_REST(2, 11, 0);
    PIN_DRIVE(2, 11, 1);
    PIN_SET(2, 11, 1);
    bool on;
    for (;;) {
        while (!still_frame(c)) {}
        if ((on = switch_back(c, &off))) break;
        if (n > least) n = n > least + step ? n - step : least;
        else if (--times) n = most;
        else break;
        INPUT(0x60) = DUST_LINE(n);
    }
    PIN_SET(2, 11, 0);
    PIN_REST(2, 11, 1);
    PIN_DRIVE(2, 11, 0);
    return !on;
}

static void power_pins(const uint8_t (*pins)[2], unsigned count, bool plain)
{
    for (unsigned i = 0; plain && i < count; i++) PIN_USE(pins[i][0], pins[i][1], PIN_PLAIN);
    for (unsigned i = 0; i < count; i++) PIN_SET(pins[i][0], pins[i][1], 0);
}

// Nothing is driven any more. Then the supply goes.
static void power_drop(void)
{
    for (uint32_t port = 0xfff89000; port < 0xfff89400; port += 0x40) {
        static const uint8_t registers[] = { 0xc, 0x10, 8, 4, 0 };
        REG(port + 0x18) = 0;
        for (unsigned i = 0; i < sizeof registers; i++) REG(port + registers[i]) = 0xffff0000;
    }
    POWER_HOLD &= ~1u;
    barrier();
    for (;;) {}
}

// Nothing is waiting any more. Comes back only if the switch does while the dust goes. Without the
// switch, the dust stays.
static void power_off(struct ui *u, struct exposure *e)
{
    static const uint8_t signals[][2] = { { 5, 8 }, { 5, 10 }, { 5, 0 }, { 5, 2 }, { 5, 4 }, { 5, 6 } },
                         supplies[][2] = { { 3, 1 }, { 3, 3 }, { 4, 0 }, { 5, 7 } };
    struct clock *c = u->clock;
    const uint8_t *factory = factory_data();
    LCD_LIGHT(0);
    BACKLIGHT = 0;
    shutter_rest();
    bool exclusive = card_take(c);             /* even on timeout, block new transfers until shutdown */
    finder_dark(u);
    for (uint32_t began = tick(c); !exposure_settled(e, tick(c)) && tick(c) - began < 20 + FRAME_MS;) {}
    bool live = still_may(u, e) && still_pause(), switched = !SWITCH_IS_ON;
    still_stop_input();
    if (live) still_power(e, c, LIVE_TABLE[1] | 1);
    still_quiet();
    if (KZ_MAY >= MAY_SHUTTER && live && factory && switched && !dust_off(c, factory) && still_mode(e, c, false)) {
        power_wait(c, 2 * FRAME_MS);
        still_consume();
        exposure_again(e, tick(c));
        if (finder_on()) finder_place(u);
        else LCD_LIGHT(1);
        BACKLIGHT = backlight(u);
        u->redraw = true;
        still.on = tick(c);
        card_give();
        return;
    }
    still_quiet();
#ifdef KZ_XE2_COLD
    lens_leaves(u);
#endif
    if (exclusive && STORE->sectors) card_move(c, 0, 0, 0, 0, true);     /* the card may still be busy inside */
    PIN_DRIVE(11, 2, 1);
    serial_send(c, &shoe, (const uint16_t[]){ 1, 2 }, 2);
    PIN_DRIVE(11, 2, 0);
    uint32_t asleep = tick(c);
    bool finder = finder_off(c);
    if (finder) asleep -= LCD_CALM_MS;          /* the LCD is off already, and so is its clock */
    else {
        serial_send(c, &panel, &(uint16_t){ (uint16_t)(1 << 8 | (factory ? factory[LCD_SLEEPS] : 0x10)) }, 1);
        asleep = tick(c);
    }
    PIN_SET(5, 1, 0);
    power_wait(c, 1);
    power_pins(signals, sizeof signals / 2, true);
    clocks_on(0x24, 7u << 28);                  /* the sensor's clocks */
    clocks_off(0x30, 0x8000u);
    power_wait(c, 1);
    power_pins(supplies, sizeof supplies / 2, false);
    power_wait(c, 25);
    PIN_SET(4, 2, 0);
    while (tick(c) - asleep <= LCD_CALM_MS) {}
    PIN_SET(12, 2, 0);
    power_wait(c, 2);
    if (!finder) {
        LCD(0) &= ~1u;
        LCD(0x84) &= ~7u;
        LCD(0) = 0x10000;
        LCD(0) = 0;
    }
    serial_write(c, &light, 1, 0);
    power_wait(c, 1);
    serial_write(c, &light, 0, 0);
    power_wait(c, 1);
    REG(0xfff86004) = 0;
    power_note(c);
    serial_write(c, &controller, 0x60, 0xf0);
    power_drop();
}
