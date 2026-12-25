// When the camera switches itself off: two minutes after the last button or dial, as with Fuji's
// software, and before the battery is too weak. TRACE 27 is another time than two minutes, in ms. The factory's data has the voltages, as the
// upper eight of the converter's ten bits, and for how many seconds.
#define BATTERY VOLTAGE(5)
enum { BATTERY_LOW = 0x383, BATTERY_LOW_FOR = 0x380, BATTERY_END = 0x385, BATTERY_END_FOR = 0x382,
       NOBODY_FOR = 120000 /* ms */ };

// One that has been low stays so: it recovers a little when less is asked of it.
static bool battery_ends(struct ui *u, uint32_t ms)
{
    static uint32_t low_since, end_since, told;
    static bool low, end;
    const uint8_t *factory = factory_data();
    if (!factory) return false;
    uint32_t level = BATTERY;
    if (level >= factory[BATTERY_LOW] * 4u) low_since = ms;
    if (level >= factory[BATTERY_END] * 4u) end_since = ms;
    bool first = !low;
    low |= ms - low_since > factory[BATTERY_LOW_FOR] * 1000u;
    end |= ms - end_since > factory[BATTERY_END_FOR] * 1000u;
    if (low && !still.notice && (first || ms - told > 60000)) {
        still_notice(u, KZ_BATTERY_LOW);
        told = ms;
    }
    return end;
}

static bool nobody_there(const struct ui *u, uint32_t ms)
{
    static uint32_t since, last, steps, presses;
    static uint8_t speed;
    static int8_t compensation;
    bool busy = ms - last > 50 || ui_buttons() || store_waits();        /* or a photo or a file came between */
    last = ms;
    if (busy || u->steps != steps || u->presses != presses || u->dials.speed != speed || u->dials.compensation != compensation) {
        steps = u->steps;
        presses = u->presses;
        speed = (uint8_t)u->dials.speed;
        compensation = (int8_t)u->dials.compensation;
        since = ms;
    }
    return ms - since >= (TRACE(27) ? TRACE(27) : NOBODY_FOR);
}

// Photos that wait are stored first, unless the card takes more than a minute.
static void power_watch(struct ui *u)
{
    static uint32_t since;
    uint32_t ms = tick(u->clock);
    bool off = battery_ends(u, ms);
    off |= nobody_there(u, ms);
    if (!off) since = ms;
    else if (!store_waits() || ms - since > 60000) power_off(u, &exposure);
}
