// Run the standalone driver's negotiation against a scripted controller.
// The virtual camera's usual SDHC card always declines the voltage switch.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static struct {
    uint16_t half[132];
    uint32_t word[64], parent, pins, requests[4], starts, cycles, tunes, switches;
    uint8_t factory[0x300], answer[64], modes;
    bool present, locked, reject, bad_low, bad_high, refuse_mode, no_clock, no_factory, missing, silence, bad_pattern;
    unsigned tune_after;
} bus;
static struct { uint32_t address, sectors, locked, scan; } store;
struct clock { uint32_t ms; };
#define STORE (&store)
#define SD(o) (*host_word(o))
#define SD16(o) bus.half[(o) / 2]
#define PINS(o) bus.pins
#define ANSWER(i) bus.answer[i]
#define CARD_IS_IN bus.present
#define CARD_IS_LOCKED bus.locked
enum { KZ_MAY = 2, MAY_STORE = 2 };
static uint32_t *host_word(unsigned offset)
{
    // Complete a non-DMA tuning command on the first status read.
    if (offset == 0x30 && bus.word[3] == 0x133a0010) {
        assert(bus.word[1] == 0x10040 && !bus.word[2] && (bus.word[0x34 / 4] & 0x20));
        assert(SD16(0x3e) == 0x4b && !bus.parent);
        bus.word[3] = 0;
        bus.word[0x30 / 4] = bus.silence ? 0 : 0x20;
        if (++bus.tunes == bus.tune_after) SD16(0x3e) = bus.bad_pattern ? 0xb : 0x8b;
        if (bus.missing) bus.present = false;
    }
    return &bus.word[offset / 4];
}
static void barrier(void) {}
static const uint8_t *factory_data(void) { return bus.no_factory ? NULL : bus.factory; }
static void clocks_on(unsigned off, unsigned value) { assert(off == 0x30 && value == 0x200); }
static void clocks_change(unsigned off, unsigned mask, unsigned value)
{
    assert(off == 0x28);
    bus.parent = (bus.parent & ~mask) | value;
}
static uint32_t tick(struct clock *c)
{
    if (SD16(0x2e) & 0x100) SD16(0x2e) = SD16(0x3e) = 0;
    if ((SD16(0x2c) & 1) && !bus.no_clock) SD16(0x2c) |= 2;
    return c->ms++;
}
static void power_wait(struct clock *c, unsigned ms)
{
    if (ms == 10) {
        assert(!SD16(0x28) && !(SD16(0x2c) & 4));
        bus.cycles++;
    }
    if (ms == 50) assert(SD16(0x28) == 0xbc0 && SD16(0x3e) == 8 && !(SD16(0x2c) & 4));
    if (ms == 2 && SD16(0x3e) == 8 && !bus.bad_high) SD(0x24) = 0xf00000;
    c->ms += ms;
}
static bool card_command(struct clock *c, unsigned cmd, uint32_t arg)
{
    (void)c;
    SD(0x10) = 0;
    switch (cmd >> 8) {
    case 8: SD(0x10) = 0x1aa; break;
    case 41:
        assert(bus.starts < 4 && SD16(0x28) == 0xfc0);
        bus.requests[bus.starts++] = arg;
        SD(0x10) = 0xc0100000 | (bus.reject ? 0 : arg & 0x1000000);
        break;
    case 11:
        assert(bus.requests[bus.starts - 1] & 0x1000000);
        bus.switches++;
        SD(0x24) = bus.bad_low ? 0x100000 : 0;
        break;
    case 3: SD(0x10) = 3 << 16; break;
    case 9: SD(0x1c) = 1 << 22; SD(0x14) = 0x3fff00; break;
    }
    return true;
}
static bool card_tells(struct clock *c, unsigned cmd, uint32_t arg, unsigned bytes)
{
    (void)c;
    memset(bus.answer, 0, sizeof bus.answer);
    if (cmd == 0x333a) {
        assert(bytes == 8);
        ANSWER(0) = 2;
        return true;
    }
    assert(cmd == 0x63a && bytes == 64);
    if (arg == 1) {
        ANSWER(13) = bus.modes;
        ANSWER(7) = 15;
    } else {
        assert(bus.modes & (1 << (arg & 15)));
        assert((arg & ~15u) == (SD16(0x3e) & 8 ? 0x80ff3ff0 : 0x80fffff0));
        ANSWER(15) = (uint8_t)(arg >> 8);
        ANSWER(16) = bus.refuse_mode ? 15 : (uint8_t)arg;
    }
    return true;
}
#include "xe2/sd_bus.h"

static void reset_bus(void)
{
    memset(&bus, 0, sizeof bus);
    memset(&store, 0, sizeof store);
    bus.present = true;
    bus.modes = 15;
    bus.tune_after = 3;
    for (unsigned i = 0; i < 4; i++) bus.factory[0x2de + i * 2] = (uint8_t)(i + 1);
}
int test_sd_bus(void)
{
    struct clock c = {0};
    reset_bus();
    assert(card_start(&c) && bus.tunes == 3 && !bus.cycles && SD16(0x3e) == 0x8b);
    assert(store.sectors == 16777216 && store.scan && !store.locked && !(SD(0x34) & 32));
    assert(bus.pins == 4 * 64 && card_slower(&c) && !card_slower(&c) && SD16(0x3e) == 0x8b);
    reset_bus();
    bus.tune_after = 0;
    assert(card_start(&c) && bus.tunes == 40 && bus.cycles == 1 && bus.switches == 2);
    assert(SD16(0x3e) == 10 && bus.parent == 0x30000 && bus.pins == 3 * 64);
    reset_bus();
    bus.silence = true;
    assert(card_start(&c) && bus.cycles == 1 && bus.tunes == 1 && SD16(0x3e) == 10);
    reset_bus();
    bus.bad_pattern = true;
    assert(card_start(&c) && bus.cycles == 1 && bus.tunes == 3 && SD16(0x3e) == 10);
    for (unsigned cap = 1; cap <= 4; cap++) {
        reset_bus();
        bus.factory[0x2e6] = (uint8_t)cap;
        assert(card_start(&c) && (SD16(0x3e) & 7) == cap - 1 && bus.pins == cap * 64);
    }
    reset_bus();
    bus.modes = 3;
    bus.locked = true;
    assert(card_start(&c) && SD16(0x3e) == 9 && store.locked && !bus.tunes);
    reset_bus();
    bus.reject = true;
    assert(card_start(&c) && !bus.switches && SD16(0x28) == 0xfc2 && !SD16(0x3e));
    reset_bus();
    bus.no_factory = true;
    assert(card_start(&c) && bus.requests[0] == 0x40100000 && !bus.switches);
    for (unsigned i = 0; i < 2; i++) {
        reset_bus();
        bus.bad_low = i == 0;
        bus.bad_high = i == 1;
        assert(card_start(&c) && bus.cycles == 1 && bus.requests[1] == 0x40100000 && !SD16(0x3e));
    }
    reset_bus();
    bus.refuse_mode = true;
    assert(card_start(&c) && bus.cycles == 2 && !SD16(0x3e) && SD16(0x2c) >> 8 == 1);
    reset_bus();
    bus.no_clock = true;
    assert(!card_start(&c) && !store.sectors && store.locked && !SD16(0x28));
    reset_bus();
    bus.missing = true;
    assert(!card_start(&c) && !store.sectors && store.locked && !SD16(0x28));
    puts("PASS  X-E2 SD bus voltage, speed limits, tuning, removal and fallbacks (scripted host)");
    return 0;
}
