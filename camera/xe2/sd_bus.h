// Standalone X-E2 4.11. The caller supplies the host registers, clock,
// command and DMA primitives. Only card_start publishes a usable volume.
enum { CARD_FIRST = 0x40, CARD_USUAL = 1, CARD_FAST = 0, CARD_18 = 8,
       CARD_SDR50 = 2, CARD_SDR104 = 3, CARD_TUNE = 64, CARD_TUNED = 128 };

static bool card_clock(struct clock *c, unsigned divider, unsigned mode)
{
    const uint8_t *factory = factory_data();
    SD16(0x2c) = 1;                       // stop SDCLK before changing its source
    clocks_change(0x28, 0xf0000, mode == CARD_SDR104 ? 0 : mode == CARD_SDR50 ? 0x30000 : 0x60000);
    if (factory) {
        factory += 0x2de + 2 * mode;
        PINS(0x41c) = (PINS(0x41c) & 0xfffc003f) | (factory[0] & 15u) << 6 | (uint32_t)factory[1] << 10;
    }
    SD16(0x2c) = (uint16_t)(divider << 8 | 1);
    for (uint32_t began = tick(c); !(SD16(0x2c) & 2);)
        if (tick(c) - began >= 10) return false;
    SD16(0x2c) = (uint16_t)(divider << 8 | 7);
    return true;
}

// Once the card accepts S18R there is no in-place return to 3.3 V.
static bool card_voltage(struct clock *c)
{
    enum { DAT = 0xf00000 };
    if (!card_command(c, 0xb1a, 0) || SD(0x10) & 0xfdffe008u) return false;
    power_wait(c, 1);
    if (SD(0x24) & DAT) return false;
    SD16(0x2c) = 1;
    SD16(0x28) = 0xbc0;
    SD16(0x3e) = CARD_18;
    power_wait(c, 50);                    // Fuji's settling interval
    if (!(SD16(0x3e) & CARD_18) || !card_clock(c, CARD_USUAL, 0)) return false;
    power_wait(c, 2);
    return CARD_IS_IN && (SD(0x24) & DAT) == DAT;
}

// SDHCI tuning is a 64-byte single-block read without DMA. The host
// samples the tuning pattern internally and reports Buffer Read Ready.
static bool card_tuning_block(struct clock *c)
{
    uint32_t began = tick(c);
    while (SD(0x24) & 3) if (tick(c) - began >= 10) return false;
    SD(0x30) = 0xffffffff;
    SD(4) = 0x10040;
    SD(8) = 0;
    SD(12) = 0x133a0010;
    uint32_t status;
    do status = SD(0x30); while (!(status & 0xffff8020) && tick(c) - began < 10);
    SD(0x30) = status;
    return (status & 0xffff8020) == 0x20 && !(SD(0x10) & 0xfdffe008u);
}

static bool card_tune(struct clock *c)
{
    uint32_t enable = SD(0x34), began = tick(c);
    SD(0x34) = enable | 0x20;             // buffer ready, controller consumes the pattern
    SD16(0x3e) = CARD_18 | CARD_SDR104 | CARD_TUNE;
    bool ok = false;
    for (unsigned i = 0; i < 40 && tick(c) - began < 150 && CARD_IS_IN; i++) {
        if (!card_tuning_block(c)) break;
        uint16_t control = SD16(0x3e);
        if (!(control & CARD_TUNE)) {
            ok = (control & CARD_TUNED) != 0;
            break;
        }
    }
    SD(0x34) = enable;
    SD(4) = 0x200;
    return ok;
}

// Function group 1 selects the speed, group 4 the current limit. A factory
// cap can exclude faster modes. Never request an unadvertised intermediate mode.
static bool card_hurries(struct clock *c, bool uhs, unsigned limit)
{
    enum { NEXT_IS_ITS_OWN = 0x371a, ABOUT = 0x333a, SWITCH = 0x63a };
    if (!card_command(c, NEXT_IS_ITS_OWN, STORE->address << 16) || !card_tells(c, ABOUT, 0, 8)) return false;
    if (!(ANSWER(0) & 15)) return !uhs;
    if (!card_tells(c, SWITCH, 1, 64)) return false;
    if (!uhs) {
        if (!(ANSWER(13) & 2)) return true;
        if (!card_tells(c, SWITCH, 0x80fffff1, 64)) return false;
        return (ANSWER(16) & 15) != 1 || card_clock(c, CARD_FAST, 1);
    }
    unsigned mode = limit, current = 3;
    while (mode && !(ANSWER(13) & (1u << mode))) mode--;
    while (current && !(ANSWER(7) & (1u << current))) current--;
    if (!(ANSWER(13) & (1u << mode)) || !(ANSWER(7) & (1u << current))) return false;
    if (!card_tells(c, SWITCH, 0x80ff0ff0 | current << 12 | mode, 64) ||
        (ANSWER(16) & 15) != mode || ANSWER(15) >> 4 != current) return false;
    SD16(0x2c) = 1;
    SD16(0x3e) = (uint16_t)(CARD_18 | mode);
    if ((SD16(0x3e) & 15) != (CARD_18 | mode) || !card_clock(c, mode ? CARD_FAST : CARD_USUAL, mode)) return false;
    return mode != CARD_SDR104 || card_tune(c);
}

// Slow only the clock after a transfer error. Keep the selected signaling
// voltage and host function until the next full initialization.
static bool card_slower(struct clock *c)
{
    if (!STORE->sectors || SD16(0x2c) >> 8 != CARD_FAST) return false;
    return card_clock(c, CARD_USUAL, 0);
}

// From no power to a card that takes and gives blocks on four lines. Only SDHC and later, which count
// in blocks: older ones have 2 GB at most. How many blocks, or 0 without a card or with another one.
static uint32_t card_opens(struct clock *c, bool *uhs)
{
    enum { GO = 0, ALL_IDS = 0x209, ADDRESS = 0x31a, SELECT = 0x71b, CHECK = 0x81a, SIZE = 0x909, BLOCK = 0x101a, NEXT_IS_ITS_OWN = 0x371a,
           LINES = 0x61a, CONDITION = 0x2902, PULL_UP = 0x2a1a, BLOCKS = 1 << 30 };
    STORE->sectors = STORE->address = 0;
    STORE->locked = 1;
    if (!CARD_IS_IN) return 0;
    clocks_change(0x28, 0xf0000, 0x60000);
    clocks_on(0x30, 0x200);
    SD16(0x28) = 0;
    SD16(0x2e) = 0x100;
    for (uint32_t began = tick(c); SD16(0x2e) & 0x100 && tick(c) - began < 10;) {}
    if (SD16(0x2e) & 0x100 || !card_clock(c, CARD_FIRST, 0)) return 0;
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
        if (!card_command(c, NEXT_IS_ITS_OWN, 0) || !card_command(c, CONDITION, *uhs ? 0x41100000 : 0x40100000)) return 0;
        if (SD(0x10) & (1u << 31)) break;
        if (tick(c) - began > 1000) return 0;
    }
    if (!(SD(0x10) & BLOCKS)) return 0;
    *uhs = *uhs && (SD(0x10) & (1u << 24));
    if (*uhs && !card_voltage(c)) return 0;
    if (!card_command(c, ALL_IDS, 0) || !card_command(c, ADDRESS, 0)) return 0;
    uint32_t card = SD(0x10) & 0xffff0000;
    if (!card_command(c, SIZE, card) || SD(0x1c) >> 22 != 1) return 0;
    uint32_t sectors = ((SD(0x14) >> 8 & 0x3fffff) + 1) << 10;
    if (!card_clock(c, CARD_USUAL, 0)) return 0;
    if (!card_command(c, SELECT, card) || !card_command(c, BLOCK, 0x200) ||
        !card_command(c, NEXT_IS_ITS_OWN, card) || !card_command(c, PULL_UP, 0) ||
        !card_command(c, NEXT_IS_ITS_OWN, card) || !card_command(c, LINES, 2)) return 0;
    SD16(0x28) = *uhs ? 0xbc2 : 0xfc2;
    SD(0x30) = 0xffffffff;
    STORE->address = card >> 16;
    return sectors;
}

static bool card_start(struct clock *c)
{
    const uint8_t *factory = factory_data();
    unsigned cap = factory ? factory[0x2e6] : 1;
    STORE->locked = 1;
    STORE->sectors = STORE->address = 0;
    if (!CARD_IS_IN) return false;
    // A failed high-speed selection must leave both ends in a known mode.
    // Start again with less speed, then without S18R, then without CMD6.
    enum { BEST, LOWER, LEGACY, BASIC };
    unsigned limit = cap && cap <= 4 ? cap - 1 : CARD_SDR104;
    unsigned first = factory && cap <= 4 ? BEST : LEGACY;
    for (unsigned step = first; step <= BASIC && CARD_IS_IN;) {
        if (step != first) {
            SD16(0x2c) = 1;
            SD16(0x28) = 0;
            power_wait(c, 10);
        }
        bool uhs = step < LEGACY;
        uint32_t sectors = card_opens(c, &uhs);
        if (sectors && (step == BASIC || card_hurries(c, uhs, limit)) && CARD_IS_IN) {
            STORE->locked = KZ_MAY < MAY_STORE || CARD_IS_LOCKED;
            STORE->sectors = sectors;
            STORE->scan = 1;
            barrier();
            return true;
        }
        if (step == BEST && sectors && uhs && limit == CARD_SDR104) {
            limit = CARD_SDR50;
            step = LOWER;
        } else if (step < LEGACY) step = sectors && !uhs ? BASIC : LEGACY;
        else step++;
    }
    SD16(0x28) = 0;
    STORE->sectors = STORE->address = 0;
    STORE->locked = 1;
    return false;
}
