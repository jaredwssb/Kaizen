// X-E2 4.11 emulator only. What Kaizen alone has to find out about time and the card, and otherwise
// asks Fuji's software for.

// The power controller counts the seconds since 2000, in the camera's local time.
static void cold_date(struct clock *c, volatile uint8_t *date)
{
    enum { SECONDS = 0x41 };
    uint8_t d[6] = { 0, 1, 1, 0, 0, 0 };
    uint32_t seconds, low;
    do {
        seconds = low = controller_read(c, SECONDS);
        for (unsigned i = 1; i < 4; i++) seconds |= (uint32_t)controller_read(c, SECONDS + i) << 8 * i;
    } while (controller_read(c, SECONDS) != low);
    kz_date_add(d, seconds - c->ms / 1000);
    for (unsigned i = 0; i < 6; i++) date[i] = d[i];
}

#define CARD_IS_LOCKED (PORT(12) >> 6 & 1)       /* the slider on its side */
#define CARD_IS_IN (!(PORT(12) >> 7 & 1))
static bool card_command(struct clock *c, uint32_t command, uint32_t argument)
{
    uint32_t began = tick(c), status;
    SD(8) = argument;
    SD(12) = command << 16;
    do status = SD(0x30); while (!(status & 0xffff0001) && tick(c) - began < 10);
    SD(0x30) = status;
    return (status & 0xffff0001) == 1;
}

// Slow for the card's first answers, then 25 MHz.
static void card_clock(struct clock *c, uint32_t divider)
{
    SD16(0x2c) = 1;
    for (uint32_t began = tick(c); !(SD16(0x2c) & 2) && tick(c) - began < 10;) {}
    SD16(0x2c) = (uint16_t)(divider << 8 | 1);
    SD16(0x2c) = (uint16_t)(divider << 8 | 7);
}

// From no power to a card that takes and gives blocks on four lines. Only SDHC and later, which count
// in blocks: older ones have 2 GB at most. False without a card, or with another one.
static bool card_start(struct clock *c)
{
    enum { GO = 0, ALL_IDS = 0x209, ADDRESS = 0x31a, SELECT = 0x71b, CHECK = 0x81a, SIZE = 0x909, BLOCK = 0x101a, NEXT_IS_ITS_OWN = 0x371a,
           LINES = 0x61a, CONDITION = 0x2902, PULL_UP = 0x2a1a, READY = 1u << 31, BLOCKS = 1 << 30 };
    STORE->sectors = STORE->address = 0;
    STORE->locked = 1;
    if (!CARD_IS_IN) return false;
    CLOCK(0x28) = 0x60000;
    CLOCK(0x30) |= 0x200;
    SD16(0x28) = 0;
    SD16(0x2e) = 0x100;
    for (uint32_t began = tick(c); SD16(0x2e) & 0x100 && tick(c) - began < 10;) {}
    card_clock(c, 0x40);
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
    if (!card_command(c, CHECK, 0x1aa) || (SD(0x10) & 0xfff) != 0x1aa) return false;
    for (uint32_t began = tick(c);;) {
        if (!card_command(c, NEXT_IS_ITS_OWN, 0) || !card_command(c, CONDITION, 0x40100000)) return false;
        if (SD(0x10) & READY) break;
        if (tick(c) - began > 1000) return false;
    }
    if (!(SD(0x10) & BLOCKS) || !card_command(c, ALL_IDS, 0) || !card_command(c, ADDRESS, 0)) return false;
    uint32_t card = SD(0x10) & 0xffff0000;
    if (!card_command(c, SIZE, card) || SD(0x1c) >> 22 != 1) return false;
    uint32_t sectors = ((SD(0x14) >> 8 & 0x3fffff) + 1) << 10;
    card_clock(c, 1);
    if (!card_command(c, SELECT, card) || !card_command(c, BLOCK, 0x200) ||
        !card_command(c, NEXT_IS_ITS_OWN, card) || !card_command(c, PULL_UP, 0) ||
        !card_command(c, NEXT_IS_ITS_OWN, card) || !card_command(c, LINES, 2)) return false;
    SD16(0x28) = 0xfc2;
    SD(0x30) = 0xffffffff;
    STORE->address = card >> 16;
    STORE->locked = CARD_IS_LOCKED;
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
    static uint32_t steady;
    static bool gone;
    uint32_t ms = tick(u->clock);
    if (CARD_IS_IN != gone) {
        steady = ms;
        return;
    }
    if (ms - steady < (gone ? 200 : 20)) return;        /* its contacts bounce */
    if (!gone) {
        gone = true;
        STORE->sectors = 0;
        STORE->locked = 1;
    } else {
        bool taken = card_take(u->clock);
        if (taken) gone = false;
        if (taken && card_start(u->clock)) STORE->asked++;
        card_give();
        if (!taken) return;
    }
    if (u->views.view >= KZ_PHOTO && u->views.view <= KZ_DETAIL) ui_live(u);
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
        STORE->erase++;
        barrier();
    }
    card_watch(u);
    power_watch(u);
    balance_step(&u->look, tick(u->clock));
}
