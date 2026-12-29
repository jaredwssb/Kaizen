// X-E2 4.11 emulator only. What Kaizen alone has to find out about time and the card, and otherwise
// asks Fuji's software for.

static bool card_command(struct clock *c, uint32_t command, uint32_t argument)
{
    uint32_t began = tick(c), status;
    SD(8) = argument;
    SD(12) = command << 16;
    do status = SD(0x30); while (!(status & 0xffff0001) && tick(c) - began < 10);
    SD(0x30) = status;
    return (status & 0xffff0001) == 1;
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
    bool ok = (status & (FAILED | DONE)) == DONE && !(SD(0x10) & 0xfdffe008u);
    if (!ok) card_reset(c);
    SD(0x30) = 0xffffffff;
    return ok;
}

#include "../xe2/sd_bus.h"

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
