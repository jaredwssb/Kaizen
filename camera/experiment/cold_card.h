// X-E2 4.11 emulator only. What Kaizen alone has to find out about time and the card, and otherwise
// asks Fuji's software for.

// The power controller counts the seconds since 2000, in the camera's local time.
static void cold_date(struct clock *c, volatile uint8_t *date)
{
    enum { SECONDS = 0x41, TRIES = 5 };
    uint8_t d[6] = { 0, 1, 1, 0, 0, 0 };
    uint32_t seconds, low, tries = 0;
    do {
        seconds = low = controller_read(c, SECONDS);
        for (unsigned i = 1; i < 4; i++) seconds |= (uint32_t)controller_read(c, SECONDS + i) << 8 * i;
    } while (controller_read(c, SECONDS) != low && ++tries < TRIES);
    kz_date_add(d, seconds - c->ms / 1000);
    for (unsigned i = 0; i < 6; i++) date[i] = d[i];
}

static bool card_command(struct clock *c, uint32_t command, uint32_t argument)
{
    uint32_t began = tick(c), status;
    SD(8) = argument;
    SD(12) = command << 16;
    do status = SD(0x30); while (!(status & 0xffff0001) && tick(c) - began < 10);
    SD(0x30) = status;
    return (status & 0xffff0001) == 1;
}

// Slow for the card's first answers, then 25 MHz, and 50 for a card that can. The factory's data has how strong and how
// late the signals are, for the last and for all others.
enum { CARD_FIRST = 0x40, CARD_USUAL = 1, CARD_FAST = 0 };
static void card_clock(struct clock *c, uint32_t divider)
{
    const uint8_t *factory = factory_data();
    SD16(0x2c) = 1;
    if (factory) {
        factory += divider == CARD_FAST ? 0x2e0 : 0x2de;
        PINS(0x41c) = (PINS(0x41c) & 0xfffc003f) | (factory[0] & 15u) << 6 | (uint32_t)factory[1] << 10;
    }
    SD16(0x2c) = (uint16_t)(divider << 8 | 1);
    for (uint32_t began = tick(c); !(SD16(0x2c) & 2) && tick(c) - began < 10;) {}
    SD16(0x2c) = (uint16_t)(divider << 8 | 7);
}

// Something the card says about itself, in up to 64 bytes.
static uint8_t card_answer[64] __attribute__((aligned(64)));
#define ANSWER(i) (((volatile uint8_t *)PAST_CACHE((uint32_t)card_answer))[i])
static bool card_tells(struct clock *c, uint32_t command, uint32_t argument, uint32_t bytes)
{
    enum { DONE = 2, FAILED = 0xffff8000 };
    uint32_t began = tick(c), status;
    for (unsigned i = 0; i < sizeof card_answer; i++) ANSWER(i) = 0;
    SD(0) = PAST_CACHE((uint32_t)card_answer);
    SD(4) = 1 << 16 | bytes;
    SD(8) = argument;
    barrier();
    SD(12) = command << 16 | 0x11;              /* with DMA, to RAM */
    do status = SD(0x30); while (!(status & (FAILED | DONE)) && tick(c) - began < 100);
    bool ok = (status & (FAILED | DONE)) == DONE;
    if (!ok) card_reset(c);
    SD(0x30) = 0xffffffff;
    return ok;
}

// 50 MHz, if the card knows the command for it and has nothing against it. False if it is not certain what it does now.
static bool card_hurries(struct clock *c)
{
    enum { NEXT_IS_ITS_OWN = 0x371a, ABOUT = 0x333a, SWITCH = 0x63a, ASK = 1, DO = 0x80fffff1 };
    if (!card_command(c, NEXT_IS_ITS_OWN, STORE->address << 16) || !card_tells(c, ABOUT, 0, 8)) return false;
    if (!(ANSWER(0) & 15)) return true;         /* from before 2004 */
    if (!card_tells(c, SWITCH, ASK, 64)) return false;
    if (!(ANSWER(13) & 2)) return true;
    if (!card_tells(c, SWITCH, DO, 64)) return false;
    if ((ANSWER(16) & 15) == 1) card_clock(c, CARD_FAST);
    return true;
}

// What fast signals do to a card or its contacts only shows in use. It may stay as it is with a slower clock.
static bool card_slower(struct clock *c)
{
    if (!STORE->sectors || SD16(0x2c) >> 8 != CARD_FAST) return false;
    card_clock(c, CARD_USUAL);
    return true;
}

// From no power to a card that takes and gives blocks on four lines. Only SDHC and later, which count
// in blocks: older ones have 2 GB at most. How many blocks, or 0 without a card or with another one.
static uint32_t card_opens(struct clock *c)
{
    enum { GO = 0, ALL_IDS = 0x209, ADDRESS = 0x31a, SELECT = 0x71b, CHECK = 0x81a, SIZE = 0x909, BLOCK = 0x101a, NEXT_IS_ITS_OWN = 0x371a,
           LINES = 0x61a, CONDITION = 0x2902, PULL_UP = 0x2a1a, READY = 1u << 31, BLOCKS = 1 << 30 };
    STORE->sectors = STORE->address = 0;
    STORE->locked = 1;
    if (!CARD_IS_IN) return 0;
    CLOCKS(0x28) = 0x60000;
    clocks_on(0x30, 0x200);
    SD16(0x28) = 0;
    SD16(0x2e) = 0x100;
    for (uint32_t began = tick(c); SD16(0x2e) & 0x100 && tick(c) - began < 10;) {}
    card_clock(c, CARD_FIRST);
    SD16(0x28) = 0xf00;                         /* 3.3 V */
    SD16(4) = 0x200;
    SD16(0x100) = 2;
    SD16(0x104) = 0;
    SD16(0x2e) = 0xe;
    SD16(0x28) = 0xfc0;
    SD(0x38) = 0;
    SD(0x34) = 0x01ff000b;
    power_wait(c, 2);
    card_command(c, GO, 0);
    if (!card_command(c, CHECK, 0x1aa) || (SD(0x10) & 0xfff) != 0x1aa) return 0;
    for (uint32_t began = tick(c);;) {
        if (!card_command(c, NEXT_IS_ITS_OWN, 0) || !card_command(c, CONDITION, 0x40100000)) return 0;
        if (SD(0x10) & READY) break;
        if (tick(c) - began > 1000) return 0;
    }
    if (!(SD(0x10) & BLOCKS) || !card_command(c, ALL_IDS, 0) || !card_command(c, ADDRESS, 0)) return 0;
    uint32_t card = SD(0x10) & 0xffff0000;
    if (!card_command(c, SIZE, card) || SD(0x1c) >> 22 != 1) return 0;
    uint32_t sectors = ((SD(0x14) >> 8 & 0x3fffff) + 1) << 10;
    card_clock(c, CARD_USUAL);
    if (!card_command(c, SELECT, card) || !card_command(c, BLOCK, 0x200) ||
        !card_command(c, NEXT_IS_ITS_OWN, card) || !card_command(c, PULL_UP, 0) ||
        !card_command(c, NEXT_IS_ITS_OWN, card) || !card_command(c, LINES, 2)) return 0;
    SD16(0x28) = 0xfc2;
    SD(0x30) = 0xffffffff;
    STORE->address = card >> 16;
    return sectors;
}

static bool card_start(struct clock *c)
{
    uint32_t sectors = card_opens(c);
    if (sectors && !card_hurries(c)) sectors = card_opens(c);
    if (!sectors) return false;
    STORE->locked = KZ_MAY < MAY_STORE || CARD_IS_LOCKED;
    STORE->sectors = sectors;
    barrier();
    return true;
}

// Back to the live picture from anywhere.
static void ui_live(struct ui *u)
{
    bool covered = u->views.view != KZ_LIVE;
    u->opening = false;
    ui_control(u, KZ_SHUTTER_HALF);
    if (covered) playback_clear(u);
}

// Another card gets the settings too. Photo numbers go on, unless it has higher ones.
static void card_watch(struct ui *u)
{
    enum { REMOVED = 20, INSERTED = 200 };      /* its contacts bounce, and a motor starts beside them */
    static uint32_t absent, present;
    static bool gone;
    uint32_t ms = tick(u->clock);
    bool changed = false;
    if (!CARD_IS_IN) {
        absent = ms;
        // `present` is old if core 0 did not look for some time. Then this may be another card already.
        if (!gone && (ms - present >= REMOVED || STORE->erase != STORE->erased)) {
            STORE->locked = 1;
            STORE->sectors = 0;
            STORE->generation++;
            barrier();
            changed = gone = true;
        }
    } else if (!gone) {
        present = ms;
        return;
    } else if (ms - absent >= INSERTED && still.state == STILL_READY && !STORE->used) {
        bool taken = card_take(u->clock);
        if (taken) {
            changed = true;
            gone = false;
            present = ms;
            if (card_start(u->clock)) STORE->asked++;
        }
        card_give();
    }
    if (u->views.erase || u->views.erase_now) {
        u->views.erase = u->views.erase_now = false;
        u->redraw = true;
    }
    if (changed && u->views.view >= KZ_PHOTO && u->views.view <= KZ_DETAIL) ui_live(u);
}

// What About says: what this build may do, how far the start came (7 is all the way) and its ms, crashes, and why the last
// photo and the lens failed. See docs/first-start.md.
static void cold_reports(struct kz_views *v)
{
    v->reports = true;
    v->report[0] = KZ_MAY;
    v->report[1] = (uint16_t)(TRACE(31) >> 16);
    v->report[2] = (uint16_t)TRACE(31);
    v->report[3] = (uint16_t)(STATE->crashes + STATE->trouble * 100 + (STATE->crash.kind && !STATE->crashes ? 50 : 0));
    v->report[4] = (uint16_t)TRACE(21);
    v->report[5] = (uint16_t)TRACE(28);
}

// With every turn of the main loop. The shutter button comes first wherever the camera is: when
// nothing covers the live picture any more, still_step sees that it is held.
static void cold_step(struct ui *u)
{
    if (u->shutter) {
        u->shutter = false;
        ui_live(u);
    }
    if (u->views.erase_now) {
        u->views.erase_now = false;
        if (STORE->erase != STORE->erased) return;
        if (!CARD_IS_IN || CARD_IS_LOCKED || !STORE->sectors || STORE->locked) still_notice(u, KZ_NOT_ERASED);
        else {
            STORE->erase_generation = STORE->generation;
            barrier();
            STORE->erase++;
            barrier();
        }
    }
    if (u->views.view == KZ_SETUP) cold_reports(&u->views);
}

// Runs even with the button held. Never delay the curtains to initialize a new card.
static void cold_watch(struct ui *u)
{
    card_watch(u);
    power_watch(u);
    if (TRACE(31) >> 16 == 7) lamp(false, store_waits());
}
