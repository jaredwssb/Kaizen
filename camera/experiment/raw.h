// X-E2 4.11 emulator only. Fuji has already started the sensor clock.
// Borrow the strip's scratch RAM while shooting, never the saved display.
#include "../xe2/xtrans.h"
enum { WIDTH = 360, HEIGHT = 240, RAW_PITCH = 384, RAW_COUNT = RAW_PITCH * (HEIGHT + 4) };
#include "tiff.h"
_Static_assert(RAW_COUNT * 2 + TIFF_BYTES <= STRIP * 4, "burst exceeds strip scratch");
#define INPUT(o) REG(0xfff10000u + (o))
#define RAW_BUFFER ((uint16_t *)((uintptr_t)UI_DRAWN | 0x40000000u))
#define RAW_FILE ((uint8_t *)(RAW_BUFFER + RAW_COUNT))

// TRACE 12 requests 3 or 7 fps, 13 publishes the sequence number, 14
// acknowledges host consumption, 15 reports activity and 16 reports errors.
static struct {
    struct kz_sites sites[36][3];
    uint16_t lift[1024];
    uint32_t start, published, row, look;
    enum { RAW_READY, RAW_READING, RAW_DEVELOPING, RAW_PUBLISHED, RAW_FAILED } state;
    bool held;
} burst;

static void raw_stop(void)
{
    INPUT(4) = 0;
    INPUT(0x378) = 0;
    INPUT(0x36c) = 1;
    INPUT(0x14) = INPUT(0x18) = INPUT(0x370) = INPUT(0x374) = 0;
    barrier();
}

static bool raw_step(struct ui *u, uint32_t ms, uint32_t buttons)
{
    unsigned rate = TRACE(12);
    bool full = buttons & 8;
    if (!full) burst.held = false;
    if (burst.state == RAW_READY) {
        if ((rate != 3 && rate != 7) || u->views.view != KZ_LIVE ||
            u->menu.mode != KZ_SHOOTING || u->opening || !(buttons & 12)) {
            burst.held = false;
            TRACE(15) = 0;
            return false;
        }
        if (!full || (burst.held && ms - burst.start < (rate == 3 ? 334u : 143u))) return true;
        // Only claim the observed idle channel and window. No IRQ delivery.
        if (INPUT(4) || INPUT(0x14) || INPUT(0x18) || INPUT(0x35c) ||
            INPUT(0x370) || INPUT(0x374) || INPUT(0x378) || INPUT(0x37c) ||
            (INPUT(0x24) & 0x3fff) != 4992 || !u->look.on) {
            TRACE(16) = 1;
            burst.state = RAW_FAILED;
            return true;
        }
        burst.held = true;
        burst.start = ms;
        burst.look = u->menu.committed[KZ_LOOK];
        look_lift(u->look.lift, burst.lift);
        TRACE(15) = 1;
        TRACE(16) = 0;
        // A 14-bit sample cannot equal this sentinel. The virtual DMA
        // engine commits rows in order and does not expose a polled IRQ.
        ((volatile uint16_t *)RAW_BUFFER)[RAW_COUNT - 1] = 0xffff;
        barrier();
        INPUT(0x14) = (2304 << 16) | (RAW_PITCH - 1);
        INPUT(0x18) = (1560 << 16) | (HEIGHT + 3);
        INPUT(0x370) = 0x300000;
        INPUT(0x374) = (uintptr_t)UI_DRAWN;
        INPUT(0x378) = 1;
        INPUT(4) = 1;
        burst.state = RAW_READING;
    } else if (burst.state == RAW_READING) {
        bool done = ((volatile uint16_t *)RAW_BUFFER)[RAW_COUNT - 1] != 0xffff;
        if (!done && ms - burst.start < 250) return true;
        raw_stop();
        if (!done) {
            TRACE(16) = 2;
            burst.state = RAW_FAILED;
        } else {
            kz_xtrans_plan(burst.sites, RAW_PITCH);
            tiff_header(RAW_FILE);
            burst.row = 0;
            burst.state = RAW_DEVELOPING;
        }
    } else if (burst.state == RAW_DEVELOPING) {
        unsigned y = burst.row++;
        // Sensor origin (2304,1560), centered crop offset (12,2).
        develop_tiff_row(RAW_FILE, y, RAW_BUFFER + (y + 2) * RAW_PITCH + 12,
                         burst.sites, burst.look, LOOK_CURVES[burst.look], burst.lift);
        if (burst.row == HEIGHT) {
            TRACE(17) = (uintptr_t)RAW_FILE & 0x3fffffff;
            TRACE(18) = TIFF_BYTES;
            barrier();
            TRACE(13)++;
            burst.published = ms;
            burst.state = RAW_PUBLISHED;
        }
    } else if (burst.state == RAW_PUBLISHED) {
        if (TRACE(14) == TRACE(13)) burst.state = RAW_READY;
        else if (ms - burst.published >= 500) {
            TRACE(16) = 3;
            burst.state = RAW_FAILED;
        }
    } else if (!(buttons & 12)) {
        // A timed-out frame no longer belongs to the host.
        TRACE(14) = TRACE(13);
        burst.state = RAW_READY;
    }
    if (burst.state == RAW_READY) {
        u->strip.valid = false;
        u->redraw = true;
        TRACE(15) = 0;
    }
    return true;
}
