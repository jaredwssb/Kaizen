// X-E2 4.11 emulator only. Kaizen starts the camera itself, right after the boot ROM. None of Fuji's
// software runs, so everything that it sets up is here, in its order and with its values. What
// differs from one camera to the next comes from the factory data in the internal flash.
#define PINS(o) REG(0xfff89000u + (o))
#define TIMING(o) REG(0xfff6d000u + (o))        /* of the LCD's lines and frames */
#define TONES(o) REG(0xfff6c000u + (o))         /* of the LCD's picture */
#define FLASH(o) REG(0xfff52000u + (o))
#define UNPACK(o) REG(0xfff43000u + (o))        /* undoes the packing of Fuji's software */
#define SIZE(o) REG(0xfff28000u + (o))          /* makes the live picture smaller */
#define FACTORY_POINTER REG(0x40bfd92cu)

enum { WAKES = 1 << 0 | 1 << 3 /* lines 32 and 35, of the two timers */, PER_MS = 3000, LCD_WAKES = 0xee9, LCD_TONES = 0xbbe, OVERLAY = 0x2b47000, LIVE_PICTURE = 0x60545c0 };
enum { FLASH_PAGE = 2048, FLASH_PAGES = 64, FLASH_BLOCK = FLASH_PAGE * FLASH_PAGES };

struct set { uint16_t at; uint32_t value; };
static void set_all(uint32_t base, const struct set *s, unsigned n)
{
    for (; n--; s++) REG(base + s->at) = s->value;
}
#define SET(base, table) set_all(base, table, sizeof(table) / sizeof *(table))

// What each of the 16 ports does, first as the board needs it before anything is on.
static void cold_pins(void)
{
    static const uint32_t ports[16][7] = {      /* function, two more, pull, level, output, strength */
        { 0x10154, 0x1554, 0x55, 0xfff, 0, 0x1, 0x555555 }, { 0, 0x5540, 0, 0xff, 0, 0xff, 0x5555 },
        { 0x4140000, 0xaaaa, 0, 0xffff, 0, 0xc0ff, 0xaaaaaaaa }, { 0x11, 0, 0, 0xffff, 0, 0xfcfa, 0xaaaaaaaa },
        { 0x400, 0xa000, 0xaa2, 0x3fff, 0, 0x21f, 0xaaaaaaa }, { 0, 0, 0, 0xfff, 0, 0xffb, 0x555555 },
        { 0x555, 0x555, 0, 0x3f, 0, 0x3f, 0 }, { 0x10, 0, 0, 0x3f, 0, 0x3b, 0x555 }, { 0, 0, 0, 0xffff, 0, 0xffff, 0 },
        { 0, 0, 0, 0xfff, 0, 0xfff, 0 }, { 0, 0, 0, 0xffff, 0, 0xffff, 0 }, { 0, 0, 0, 0xf, 0xe, 0xf, 0x15 },
        { 0, 0, 0, 0xff, 0x8, 0x1c, 0x5555 }, { 0, 0x5145, 0, 0x3ff, 0, 0x2c3, 0x55551 }, { 0, 0x5, 0, 0x3, 0, 0x3, 0x5 },
        { 0, 0, 0, 0xf, 0xd, 0xf, 0xff },
    };
    static const struct set later[] = {
        { 0x04, 0x800000 }, { 0x0c, 0xc0000000 }, { 0x84, 0x10000000 }, { 0x90, 0x3000000 }, { 0x80, 0x10001000 },
        { 0x344, 0x1000000 }, { 0x350, 0x30000 }, { 0x340, 0x1000100 }, { 0x344, 0x40000 }, { 0x34c, 0x300000 },
        { 0x340, 0x40004 }, { 0x344, 0x200000 }, { 0x34c, 0xc000000 }, { 0x340, 0x200020 },
        { 0x418, 0 }, { 0x41c, 0x552aa95 }, { 0x458, 0xffffff }, { 0x45c, 0 },      /* two more have no levels. One is the card's */
    };
    // Fuji's loader starts with this clock and nothing ever stops it. What needs it is unknown, and the emulator does without.
    clocks_on(0x30, 0x10);
    for (unsigned p = 0; p < 16; p++) {
        static const uint8_t at[7] = { 0x18, 0xc, 0x10, 8, 0, 4, 0x1c };
        for (unsigned i = 0; i < 7; i++) PINS(p * 0x40 + at[i]) = ports[p][i] | (i && i < 6 ? 0xffff0000 : 0);
    }
    SET(0xfff89000, later);
}

// The lamp beside the viewfinder. While the camera starts it says how far that has come: orange, both, then green. Later it
// is orange until all photos are on the card.
static void lamp(bool green, bool orange)
{
    PIN_SET(15, 2, !green);
    PIN_SET(15, 0, !orange);
}

// Kaizen looks at the hardware itself and takes no interrupts. But the emulated devices write
// nothing to RAM before a core has taken their line once. In the end only two timers can wake core 0.
static void cold_lines(void)
{
    enum { ON = 0x80, OFF = 0xa0, CALM = 0xe0, SEEN = 0x120 };
    static const uint16_t none[] = { 0x60, 0x100, 0x140, 0x150, 0x180, 0x190 };
    for (uint32_t core = 0xfffb3000; core <= 0xfffb4000; core += 0x1000) {
        REG(core + 0x1c0) = 0xffff;
        for (uint32_t word = 0; word < 16; word += 4) {
            REG(core + OFF + word) = REG(core + CALM + word) = REG(core + SEEN + word) = 0xffffffff;
            for (unsigned i = 0; i < sizeof none / sizeof *none; i++) REG(core + none[i] + word) = 0;
        }
        for (uint32_t line = 0; line < 0x200; line += 4) {
            REG(core + 0x400 + line) = (uint32_t)kz_undefined;      /* none is expected */
            REG(core + 0x800 + line) = 15;
        }
        REG(core + 0x1c8) = 1;
        REG(core + 0x1c4) = 0xffff;
    }
    for (uint32_t word = 0; word < 16; word += 4) {
        REG(0xfffb3000 + ON + word) = 0xffffffff;
        REG(0xfffb3000 + OFF + word) = REG(0xfffb3000 + CALM + word) = REG(0xfffb3000 + SEEN + word) = 0xffffffff;
    }
    REG(0xfffb3000 + ON + 4) = WAKES;
}

// The tick timer that Kaizen's clock reads: 10 ms again and again, 3000 steps each. Another one ends each ms.
static struct clock cold_clock(void)
{
    enum { AGAIN = 0x23 };
    TIMER = 0;
    PERIOD = 10 * PER_MS;
    REG(0xfff91008) = AGAIN;
    REG(0xfff91030) = 0;
    REG(0xfff91034) = PER_MS;
    REG(0xfff91038) = AGAIN;
    barrier();
    return start_clock(PER_MS);
}

// Core 0 sleeps until the next ms, unless it is in the middle of something, such as a photo. But while the shutter is
// open, nothing happens until the next frame. With its interrupts off, one only wakes it.
static void cold_rest(const struct ui *u)
{
    bool open = still.state == STILL_OPEN && still.frames && shutter.motor == MOTOR_OFF && (int32_t)(still.next_ms - tick(&now)) > 1;
    if (!open && (still.state > STILL_COUNTING || u->opening || u->redraw || exposure.row || balance_row)) return;
    REG(0xfffb30e4) = WAKES;
    __asm__ volatile("dsb\n wfi" ::: "memory");
}

// Start one read of the internal flash, and wait for it.
static bool flash_run(struct clock *c, uint32_t page, uint32_t column, uint32_t command)
{
    enum { START = 0x800000 };
    FLASH(0x18) = 0x8003;
    FLASH(0x20) = column;
    FLASH(0x24) = page;
    command |= FLASH(8) & 0xff77e000;
    FLASH(8) = command;
    FLASH(8) = command | START;
    for (uint32_t began = tick(c); !(FLASH(0x54) & 1);)
        if (tick(c) - began > 20) return false;
    FLASH(0x54) = 0xe0001;
    return true;
}

// One page, as the boot ROM reads it. The hardware corrects it on the way.
static bool flash_page(struct clock *c, uint32_t page, uint32_t to)
{
    enum { BAD = 0x100 };
    for (unsigned tries = 0; tries < 4; tries++) {
        FLASH(0x8a0) = 0x401000;
        FLASH(0x8a4) = to | 0x40000000;
        FLASH(0x8a8) = FLASH_PAGE;
        FLASH(0x884) = 0x10001;
        FLASH(0xe8) = 0x10003;
        FLASH(0x1c) = 0x300004;
        FLASH(4) = BAD;
        FLASH(0x58) = 0x200;
        if (!flash_run(c, page, 0, 0x13b3)) return false;
        if (!(FLASH(4) & BAD)) return true;
    }
    return false;
}

static bool flash_block(struct clock *c, uint32_t block, uint32_t to)
{
    for (uint32_t i = 0; i < FLASH_PAGES; i++)
        if (!flash_page(c, block * FLASH_PAGES + i, to + i * FLASH_PAGE)) return false;
    return true;
}

// What is noted beside a page: 2 words, all ones if the block is empty. False if the block is bad.
static bool flash_note(struct clock *c, uint32_t page, uint32_t note[2])
{
    FLASH(0x1c) = 0x300000;
    if (!flash_run(c, page, 0x200, 1)) return false;
    note[0] = FLASH(0x400);
    note[1] = FLASH(0x404);
    return (note[1] & 0xff00) == 0xff00;
}

// Fuji's software is packed in blocks one after the other, without the bad ones. The part that
// holds the sensor's settings starts at 0x19. It has to be unpacked from its start, as far as the
// last of what Kaizen needs.
static bool cold_tables(struct clock *c)
{
    enum { FIRST = 0x19, COUNT = 22, TO = 0xf6a9c0, PACKED = 0x3000000, HEADER = 20, READY = 1, FAILED = 0xf00 };
    uint32_t to = PAST_CACHE(TO), good = 0, note[2];
    clocks_on(0x2c, 0x8000000);
    UNPACK(0x8c) = 0;
    UNPACK(0) = 0;
    UNPACK(0x88) = FAILED | READY;
    for (uint32_t block = 0; good < FIRST + COUNT && block < 1024; block++) {
        if (!flash_note(c, block * FLASH_PAGES, note)) continue;
        if (good++ < FIRST) continue;
        uint32_t n = good - 1 - FIRST, header = n ? 0 : HEADER, from = PACKED + (n & 1) * FLASH_BLOCK;
        if (!flash_block(c, block, from)) return false;
        if (n) {
            uint32_t state = 0;
            for (uint32_t began = tick(c); !state && tick(c) - began < 100;) state = UNPACK(0x88) & (FAILED | READY);
            if (state != READY) return false;
            to += UNPACK(0x4c);
        }
        UNPACK(0x40) = PAST_CACHE(from + header);
        UNPACK(0x44) = FLASH_BLOCK - header;
        UNPACK(0x48) = to;
        UNPACK(0x80) = 0x30003000;
        UNPACK(0x8c) = 1;
        UNPACK(4) = 2;
        UNPACK(0x88) = READY;
    }
    power_wait(c, 10);
    bool done = good == FIRST + COUNT && (UNPACK(0x88) & (FAILED | READY)) == READY;
    UNPACK(0x8c) = 0;
    UNPACK(0x88) = FAILED | READY;
    return done;
}

// Blocks 0x37a to 0x3ff change places to wear evenly. Beside its pages each has the number it
// stands for, twice, with a bit that makes the ones in it even. Fuji's software keeps the whole of what the factory
// measured in this camera there. If that is missing, there is a shorter one near the start. A number without a block
// stands for an empty one, as in Fuji's software: the lists of bad pixels do not fill all of theirs.
static uint32_t flash_number(uint32_t note)
{
    uint32_t number[2] = { (note & 0xff) << 8 | (note >> 8 & 0xff), (note >> 8 & 0xff00) | note >> 24 };
    bool odd[2];
    for (unsigned i = 0; i < 2; i++) {
        uint32_t ones = number[i] ^ number[i] >> 8;
        ones ^= ones >> 4;
        odd[i] = 0x6996 >> (ones & 15) & 1;
    }
    if (odd[0] ? odd[1] : !odd[1] && number[0] != number[1]) return 0xffff;
    return number[odd[0]] >> 1 & 0xf7ff;
}

static bool cold_factory(struct clock *c)
{
    enum { TO = 0x2068000, BYTES = 0x420000, COUNT = BYTES / FLASH_BLOCK, NUMBER = 0x29, FIRST = 0x37a, END = 0x400,
           SHORT = 7, SHORT_BYTES = 0x42000, MARK = 0x202 };
    const volatile uint8_t *mark = (const volatile uint8_t *)PAST_CACHE(TO + MARK);
    uint16_t place[COUNT] = { 0 };
    FACTORY_POINTER = 0;                        /* RAM can still have it from the last start */
    clocks_on(0x30, 0x800);
    for (uint32_t block = FIRST, note[2]; block < END; block++) {
        if (!flash_note(c, block * FLASH_PAGES, note) || (note[1] & 0xff) != 0xff) continue;
        uint32_t number = flash_number(note[0]), at = number - NUMBER;
        if (at < COUNT && !place[at] && flash_note(c, block * FLASH_PAGES + FLASH_PAGES - 1, note) && flash_number(note[0]) == number)
            place[at] = (uint16_t)block;
    }
    for (unsigned whole = 2; whole--;) {
        uint32_t bytes = whole ? BYTES : SHORT_BYTES;
        bool ok = true;
        for (uint32_t at = 0; ok && at < bytes; at += FLASH_PAGE) {
            uint32_t n = at / FLASH_BLOCK, block = whole ? place[n] : SHORT + n;
            if (block) ok = flash_page(c, block * FLASH_PAGES + at % FLASH_BLOCK / FLASH_PAGE, TO + at);
            else if (at < SHORT_BYTES) ok = false;      /* the shorter one has these */
            else for (uint32_t i = 0; i < FLASH_PAGE; i += 4) REG(PAST_CACHE(TO + at + i)) = 0xffffffff;
            if (!at) ok = ok && mark[0] == 0x55 && mark[1] == 0xaa;
        }
        if (!ok) continue;
        for (uint32_t at = bytes; at < BYTES; at += 4) REG(PAST_CACHE(TO + at)) = 0;
        FACTORY_POINTER = PAST_CACHE(TO);
        return true;
    }
    return false;
}

static void panel_write(struct clock *c, unsigned at, unsigned value)
{
    serial_send(c, &panel, &(uint16_t){ (uint16_t)(at << 8 | value) }, 1);
}

// What the panel works with. Register, place in the factory data.
static void lcd_words(struct clock *c, const uint8_t *factory)
{
    static const uint16_t words[][2] = {
        { 4, 0xeea }, { 6, 0xeeb }, { 7, 0xeec }, { 8, 0xeed }, { 9, 0xeee }, { 0xa, 0xeef }, { 0xb, 0xef0 }, { 0xc, 0xef1 }, { 0xd, 0xef2 },
        { 0xe, 0xef3 }, { 0xf, 0xef4 }, { 0x19, 0xf6b }, { 0x1a, 0xf6c }, { 0x1c, 0xef7 }, { 0x1d, 0xef8 }, { 1, LCD_WAKES },
    };
    for (unsigned i = 0; i < sizeof words / sizeof *words; i++) panel_write(c, words[i][0], factory[words[i][1]]);
}

static void output_clear(uint32_t output)
{
    for (uint32_t at = 4; at <= 0x1bc; at += 4)
        if ((at < 0x104 && at != 0x18) || (at > 0x104 && at < 0x19c) || at == 0x1bc) REG(output + at) = 0;
    REG(output + 0x9d0) = REG(output + 0x9d4) = 0;
}

// What sends the LCD its picture: 720x480 of Kaizen's above the live one. Black for now.
static void lcd_output(const uint8_t *factory)
{
    static const struct set timing[] = {
        { 0x08, 0x11ab0086 }, { 0x0c, 0x2090028 }, { 0x10, 0x1017005f }, { 0x14, 0x3e90027 }, { 0x18, 0x5c }, { 0x1c, 0x58 },
        { 0x20, 0x2703e9 }, { 0x24, 0x58 }, { 0x28, 0x2703e9 }, { 0x2c, 0x240 }, { 0x34, 0 }, { 0x38, 0xf0000 }, { 0x00, 0x10110 },
        { 0x04, 0x31704e1 },
    }, tones[] = {
        { 0x04, 0x59f }, { 0x20, 0x7fd0000 }, { 0xc8, 0 }, { 0x34, 0 }, { 0x38, 0x1000000 }, { 0x3c, 0x1000000 }, { 0x40, 0x1000000 },
        { 0x44, 0x1000000 }, { 0x48, 0x1000000 },
    }, colors[] = {
        { 0xc4, 0x130183 }, { 0x24, 0x400 }, { 0x28, 0x4000000 }, { 0x2c, 0x4000000 }, { 0x4c, 0x4000000 }, { 0x50, 0 }, { 0x54, 0x3c8 },
        { 0x58, 0 }, { 0x5c, 0 }, { 0x60, 0x3e8 }, { 0x100, 0x4000000 }, { 0x104, 0 }, { 0x108, 0x400 }, { 0x10c, 0 }, { 0x110, 0 },
        { 0x114, 0x400 }, { 0x00, 0x10021000 },
    }, layers[] = {
        { 0x0c, 0x333 }, { 0x10, 0x2cf01df }, { 0x14, 0x2cf01df }, { 0x20, 0x2cf01df }, { 0x28, 0x2cf01df }, { 0x2c, LIVE_PICTURE },
        { 0xd4, 0x10001000 }, { 0xe8, 0x80 }, { 0x3c, 0x27f01df }, { 0x8c, 0x2cf01df }, { 0x84, 1 }, { 0xe4, 0x80 }, { 0xa4, 0x2cf01df },
        { 0xb4, OVERLAY }, { 0xf0, 0x10001000 }, { 0x00, 0xb010106 },
    };
    SET(0xfff6d000, timing);
    LCD(0) = 0x10000;
    LCD(0) = 0;
    LCD(0) = 0x10000;
    TIMING(0) = 0x110;
    LCD(0) = 0x10000;
    LCD(0) = 0;
    LCD(0) = 0x10000;
    TONES(0) = 0x21000;
    SET(0xfff6c000, tones);
    const uint8_t *t = factory + LCD_TONES;     /* a curve of 23 points, and three of 24 */
#define BYTES(p) ((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | (uint32_t)(p)[2] << 8 | (p)[3])
    for (unsigned i = 0; i < 24; i++)
        TONES(0x64 + 4 * i) = i < 5 ? BYTES(t + 4 * i) : BYTES(t + 4 * i - 1) & (i == 5 ? 0xffffff : 0xffffffff);
    SET(0xfff6c000, colors);
    TIMING(0x34) = 0x13ce0000;
    output_clear(0xfff6e000);
    SET(0xfff6e000, layers);
}

// The panel itself, step by step. Returns for how many ms it then has to be left alone, 0 at the end.
static uint32_t lcd_wake(struct clock *c, const uint8_t *factory, unsigned step)
{
    enum { FIRST = 0xee7 };
    switch (step) {
    case 0: PIN_SET(12, 2, 0); return 5;
    case 1: PIN_SET(12, 2, 1); return 10;
    case 2: panel_write(c, 1, factory[FIRST]); return 5;
    case 3: panel_write(c, 1, factory[LCD_SLEEPS]); return 7;
    default: lcd_words(c, factory); return 0;
    }
}

// The clocks for its pixels and for the blocks, the output, and the panel. The light comes last.
static void cold_screen(struct clock *c, const uint8_t *factory)
{
    CLOCKS(0x40) &= ~(1u << 28);
    clocks_off(0x24, 7u << 20);
    CLOCKS(0x40) = (CLOCKS(0x40) & ~3u) | 2;
    CLOCKS(0x40) = (CLOCKS(0x40) & ~0xf00u) | 0x300;
    REG(0xfffa0004) = (REG(0xfffa0004) & ~0x30001u) | 0x1000000;
    CLOCKS(0x58) = 0x9000f;
    CLOCKS(0x5c) = 0xa0031;
    clocks_on(0x2c, 1u << 31);
    CLOCKS(0x40) |= 1u << 28;
    for (uint32_t began = tick(c); !(CLOCKS(0x40) & 1 << 24) && tick(c) - began < 50;) {}
    REG(0xfff86000) = 0x300;                    /* the light's pulses */
    REG(0xfff86004) = 1;
    BACKLIGHT = 0;
    CLOCKS(0x0c) = 3;
    clocks_on(0x2c, 0x100);
    CLOCKS(0x48) = 0x10000000;
    clocks_change(0x24, 0x3ff0u, 0x3170);
    clocks_on(0x2c, 0x800);
    lcd_output(factory);
    LCD(0x90) = 1;
    for (uint32_t step = 0, wait; (wait = lcd_wake(c, factory, step)); step++) power_wait(c, wait);
}

// What the dials' voltages are read with.
static void cold_dials(void)
{
    static const struct set set[] = {
        { 0, 0x8000 }, { 4, 8 }, { 8, 0x3ff }, { 0xc, 0xff0b0005 }, { 0x28, 0x10 }, { 0, 0x8004 }, { 0, 0x8005 }, { 0x24, 0x3ff },
    };
    SET(0xfff8a000, set);
}

// Send lines `from` to `end` of one of Fuji's tables to the sensor: register, value.
static bool cold_send(struct clock *c, const volatile uint32_t *table, unsigned from, unsigned end)
{
    static uint8_t writes[256][2];
    for (unsigned i = from; i < end; i++) {
        writes[i - from][0] = (uint8_t)table[2 * i];
        writes[i - from][1] = (uint8_t)table[2 * i + 1];
    }
    SENSOR(0x170) = 0x101000;
    exposure_send(&exposure, writes, end - from);
    for (uint32_t began = tick(c); !exposure_sent(&exposure);)
        if (tick(c) - began > 20) return false;
    return true;
}

// The sensor from no power to 54.6 pictures a second, the way Fuji's live view has it.
static bool cold_sensor(struct clock *c)
{
    enum { ALL = 256, LIVE = 90, STANDBY = 1 };
    static const struct set power[] = {
        { 0x140, 0x800080 }, { 0x100, 0x10001 }, { 0xc0, 0x80008 }, { 0xc0, 0x20002 }, { 0x150, 0x300000 }, { 0x150, 0x30000 },
        { 0x140, 0x4000400 }, { 0x140, 0x1000100 }, { 0x150, 0x300010 }, { 0x150, 0x30001 },
    }, reset[] = { { 0x140, 0x20002 } }, signals[] = {
        { 0x14c, 0x30001 }, { 0x14c, 0x300010 }, { 0x14c, 0x3000100 }, { 0x14c, 0x30001000 },
    }, lines[] = {
        { 0x54, 0x1702c1 }, { 0x58, 0x80012483 }, { 0x5c, 7 }, { 0x7c, 0x1702c1 }, { 0x80, 0x80012483 }, { 0x84, 7 },
        { 0x60, 0x1702c1 }, { 0x64, 0x12483 }, { 0x68, 7 }, { 0x50, 3 }, { 0x78, 3 }, { 0x48, 0 },
    }, starts[] = {
        { 0x13c, 1 }, { 0xc4, 3 }, { 0xc4, 2 }, { 0xd8, 3 }, { 0xd8, 2 }, { 0x100, 3 }, { 0x100, 2 }, { 0x128, 3 }, { 0x128, 2 },
    }, data[] = {
        { 0x1cc, 0x30000 }, { 0x1cc, 0xc0000 }, { 0x1c0, 0x10000 }, { 0x1c0, 0x20000 }, { 0x1cc, 0x30001 }, { 0x1cc, 0xc0004 },
        { 0x1cc, 0xc00040 }, { 0x1cc, 0xc000400 },
    }, receiver[] = {
        { 0xac, 0x1fff }, { 0xa0, 0xd0000 }, { 0xa4, 0xd0000 }, { 0xa8, 0xd0000 }, { 0x04, 0x56 }, { 0x08, 0xfff }, { 0x0c, 0x8000000 },
        { 0x18, 0xfff }, { 0x1c, 0x9d00000 }, { 0x28, 0xfff }, { 0x2c, 0xab00000 }, { 0x38, 0xfff }, { 0x3c, 0xb600000 },
    }, input[] = { { 0x08, 0x30000 }, { 0x10, 0x2000000 }, { 0x0c, 0x10000 }, { 0x24, 0x1380 }, { 0x00, 0 } };
    const volatile uint32_t *all = (const volatile uint32_t *)PAST_CACHE(0x1471800), *live = (const volatile uint32_t *)PAST_CACHE(0x146f348);
    volatile uint32_t *has = (volatile uint32_t *)PAST_CACHE((uint32_t)FUJI_SENSOR), *keeps = (volatile uint32_t *)PAST_CACHE((uint32_t)LIVE_TABLE);
    for (unsigned n = 0; n < ALL; n++) {
        if (all[2 * n] != n) return false;
        has[2 * n] = n;
        has[2 * n + 1] = all[2 * n + 1];
    }
    for (unsigned n = 0; n < LIVE; n++) {
        uint32_t at = live[2 * n];
        if (at >= ALL || (!n && at)) return false;
        keeps[2 * n] = at;
        keeps[2 * n + 1] = has[2 * at + 1] = live[2 * n + 1];
    }
    // To begin with: 1/100 s, and 4 times the gain. Kaizen's exposure takes it from there.
    enum { START = FRAME - LINES_USUAL, GAIN = REST_MOST - REST_MOST / 4 };
    static const uint8_t begin[][2] = { { 1, 0x80 }, { 2, 0 }, { 3, 0 }, { 5, START & 255 }, { 6, START >> 8 } };
    for (unsigned i = 0; i < sizeof begin / sizeof *begin; i++) has[2 * begin[i][0] + 1] = begin[i][1];
    for (unsigned i = 0; i < 8; i++) has[2 * (0x32 + i) + 1] = i & 1 ? GAIN >> 8 : GAIN & 255;
    const uint32_t runs = live[1];

    clocks_on(0x2c, 2);
    SENSOR(0) = SENSOR(0x150) = SENSOR(0x250) = SENSOR(0x44) = 0;
    PIN_SET(15, 3, 0);
    power_wait(c, 1);
    PIN_SET(4, 2, 1);
    power_wait(c, 1);
    SET(0xfff89000, power);
    clocks_change(0x24, 7u << 28, 3u << 28 | 1);
    CLOCKS(8) = 2;
    clocks_on(0x30, 0x8000);
    power_wait(c, 5);
    SET(0xfff89000, reset);
    power_wait(c, 2);
    SET(0xfff89000, signals);
    if (!cold_send(c, all, 0, ALL)) return false;
    SET(0xfff10000, lines);
    keeps[1] = runs | STANDBY;
    bool sent = cold_send(c, keeps, 0, LIVE) && cold_send(c, has, 1, 7) && cold_send(c, has, 0x32, 0x3a);
    keeps[1] = runs;
    if (!sent) return false;
    SET(0xfff10000, starts);
    SET(0xfff89000, data);
    for (uint32_t at = 0x10; at < 0x90; at += 4)
        if (at != 0x48 && at != 0x4c) RECEIVER(at) = 0;
    RECEIVER(0x98) = RECEIVER(0x9c) = RECEIVER(0xb0) = RECEIVER(0xb4) = 0;
    SET(0xfff11000, receiver);
    if (!cold_send(c, keeps, 0, 1)) return false;
    SET(0xfff10000, input);
    RECEIVER(0) = 3;
    RECEIVER(0) = 2;
    SENSOR(0x388) = 0;
    SENSOR(0x38c) = 0x10003;
    REG(0xfff89150) = 0x300010;
    SENSOR(0x4c) = 1;
    SENSOR(0x48) = 1;
    return true;
}

// The live picture in RAM, without software: 720x480 for the LCD, 1024x682 for the viewfinder. It has
// to be stopped to change that.
static void live_output(bool finder)
{
    static const struct set lcd[] = { { 0x08, 0x3566 }, { 0x0c, 0x1ab3 }, { 0xb0, 0x1df02cf }, { 0xb4, 0x2cf }, { 0xc4, 0x2d0 } },
                            eye[] = { { 0x08, 0x258c }, { 0x0c, 0x12ca }, { 0xb0, 0x2a903ff }, { 0xb4, 0x3ff }, { 0xc4, 0x400 } },
    picture[] = {
        { 0x04, 0x35409bf }, { 0x14, 0x36809a7 }, { 0xb8, 4 }, { 0xc0, LIVE_PICTURE }, { 0xf4, 0xf }, { 0x10, 0x10001000 },
        { 0x18, 0x36809a7 }, { 0x1c, 0 }, { 0x20, 0x40002 }, { 0xd8, 1 }, { 0x00, PICTURE_RUNS },
    };
    PICTURE(1) = 0;
    for (unsigned n = 0; n < 1000 && !(PICTURE(1) & 1); n++) {}
    REG(0xfff130d4) = 0x33ff1;
    for (uint32_t at = 0x30; at < 0xac; at += 4) REG(0xfff13000 + at) = 0x10000;
    if (finder) SET(0xfff13000, eye);
    else SET(0xfff13000, lcd);
    SET(0xfff13000, picture);
    live.scale = finder ? 91 : 64;
    live.line = finder ? 2048 : 1440;
}

// From the sensor to there: color and size. Kaizen's exposure and looks go on from here.
static void cold_live(void)
{
    static const struct set size[] = {
        { 0x04, 0 }, { 0x08, 0 }, { 0x0c, 0x42001a }, { 0x40, 0x120074 }, { 0x44, 0x608c0 }, { 0x48, 0x4e }, { 0x4c, 0x700 },
        { 0x50, 0 }, { 0x54, 0 }, { 0x00, 0x10000200 },
    }, input[] = { { 0x10, 0x2000000 }, { 0x28, 0x9bf }, { 0x2c, 0x354 }, { 0x30, 0 } }, color[] = {
        { 0x000, 0x1111115 }, { 0x004, 0x51411000 }, { 0x008, 0x11 }, { 0x100, 0x10000 }, { 0x104, 0xa00002 }, { 0x108, 0x30110097 },
        { 0x10c, 0x1802 }, { 0x110, 0xb400b4 }, { 0x114, 0x1800b4 }, { 0x118, 0x3fff0000 }, { 0x11c, 0x350076 }, { 0x120, 0x2a0081 },
        { 0x124, 0x23008f }, { 0x128, 0x1a00b1 }, { 0x208, 0x40802 }, { 0x20c, 0x101010 }, { 0x210, 0x5c80303 }, { 0x300, 0xc0e06 },
        { 0x540, 0x3fff0000 }, { 0x60c, 0xc8a06428 }, { 0x610, 0x80 }, { 0x614, 0x80 }, { 0x618, 0x80 }, { 0x61c, 0x80 }, { 0x620, 0x80 },
        { 0x700, 0x10101010 }, { 0x800, 0x100 }, { 0x804, 0 }, { 0x808, 0x3c00000 }, { 0x80c, 0 }, { 0x810, 0 }, { 0x814, 0 },
        { 0x818, 0x966432 }, { 0x81c, 0x4040404 }, { 0x820, 0x7d2d }, { 0x824, 0x800080 }, { 0x828, 0x7d00 }, { 0x82c, 0x1a },
        { 0x830, 0x404051f }, { 0x834, 0x203 }, { 0x838, 0x20001c },
    };
    clocks_on(0x2c, 4);
    SIZE(0) = 0;
    clocks_on(0x2c, 8);
    SET(0xfff10000, input);
    SET(0xfff19000, color);
    SET(0xfff28000, size);
    clocks_on(0x2c, 0x4000);
    for (uint32_t at = LIVE_PICTURE; at < LIVE_PICTURE + SCREEN * 2; at += 4) REG(PAST_CACHE(at)) = 0x80800000;
    live_output(false);
    LCD(0) |= 1;
    // What Fuji's software leaves behind, with the usual white balance.
    volatile uint32_t *look = (volatile uint32_t *)PAST_CACHE(FUJI_LOOK_AT);
    look[0x3c / 4] = BALANCE_GREEN << 16 | BALANCE_RED;
    look[0x40 / 4] = BALANCE_BLUE;
    look[0x98 / 4] = 0x65554322;
    look[0x9c / 4] = 6;
    FUJI_HOLDS_LOOK = 1;
    PICTURE_POINTER = LIVE_PICTURE;
}
