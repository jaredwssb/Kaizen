// Independent ARM experiment. The board models an X-Trans DMA engine
// and asynchronous preview completions. No Fuji task or peripheral is used.
#include "menu.h"
#include "xe2/color.h"
#include "xe2/xtrans.h"

enum { WIDTH = 360, HEIGHT = 240, PITCH = WIDTH + 4, SLOTS = sizeof looks / sizeof *looks };
_Static_assert((int)SLOTS == (int)KZ_RECIPE_COUNT, "each recipe has a color transform");
#include "tiff.h"

struct devices {
    uint32_t key, completion, success, token, target, state, started, finished, rejected;
    uint32_t generation; // Zero while unavailable. Changes if the input buffer is replaced.
    uint32_t destination, samples, trigger, completed, transferred, cancel;
};
static volatile struct devices *const board = (volatile struct devices *)0x30000000;
static const uint16_t *const sensor = (const uint16_t *)0x400000;
static struct kz_sites plan[36][3];
static uint8_t *const file = (uint8_t *)0x220000;
static struct kz_menu menu;
static uint8_t curves[SLOTS][1024];
static uint16_t lift[1024];

// Only a completed confirmation changes the shooting configuration.
// A frame already being developed owns its original recipe until the last row.
static struct {
    unsigned configured, active, row;
    uint32_t generation, request, waiting;
} camera;

static void configure(void)
{
    camera.configured = menu.committed[KZ_LOOK];
}

enum { BUSY = 1, NO_FRAME, FRAME_CHANGED, UNKNOWN_LOOK, TIMEOUT, SHORT_FRAME };

static void shoot(void)
{
    if (camera.configured >= SLOTS) {
        board->rejected = UNKNOWN_LOOK;
        return;
    }
    if (camera.row < HEIGHT) {
        board->rejected = BUSY;
        return;
    }
    camera.generation = board->generation;
    if (!camera.generation) {
        board->rejected = NO_FRAME;
        return;
    }
    camera.active = camera.configured;
    camera.row = 0;
    board->started = camera.active;
    if (!++camera.request) ++camera.request;
    camera.waiting = 32;
    board->destination = (uintptr_t)sensor;
    board->samples = PITCH * (HEIGHT + 4);
    board->trigger = camera.request;
}

static void develop_row(void)
{
    if (camera.row == HEIGHT) return;
    if (camera.waiting) {
        if (board->completed != camera.request) {
            if (!--camera.waiting) {
                board->cancel = camera.request;
                camera.row = HEIGHT;
                board->rejected = TIMEOUT;
            }
            return;
        }
        camera.waiting = 0;
        if (board->transferred != PITCH * (HEIGHT + 4)) {
            camera.row = HEIGHT;
            board->rejected = SHORT_FRAME;
            return;
        }
        tiff_header(file);
    }
    unsigned slot = camera.active;
    // The catalog's active origin (0,62) starts on phase (0,2).
    develop_tiff_row(file, camera.row, sensor + (camera.row + 2) * PITCH + 2,
                     plan, slot, curves[slot], lift);
    __asm__ volatile("" ::: "memory");
    if (board->generation != camera.generation) {
        camera.row = HEIGHT;
        board->rejected = FRAME_CHANGED;
    } else if (++camera.row == HEIGHT) {
        board->finished = TIFF_BYTES;
    }
}

void run(void)
{
    for (unsigned i = 0; i < SLOTS; i++) look_curve(&looks[i], curves[i]);
    look_lift(look_lifts[0], lift);     // this board has no exposure to change
    kz_xtrans_plan(plan, PITCH);
    camera.row = HEIGHT;
    configure();
    for (;;) {
        // The shutter wins a tie with a late preview completion.
        enum kz_control key = kz_xe2_control(board->key);
        enum kz_menu_mode before = menu.mode;
        if (key != KZ_UNMAPPED) kz_menu_press(&menu, key);
        if (key == KZ_SHUTTER_FULL) shoot();
        uint32_t completion = board->completion;
        if (completion) kz_menu_complete(&menu, completion, board->success != 0);
        if (before != KZ_SHOOTING && menu.mode == KZ_SHOOTING &&
            key != KZ_SHUTTER_HALF && key != KZ_SHUTTER_FULL)
            configure();
        uint32_t token = kz_menu_request(&menu);
        if (token) {
            board->target = menu.target;
            board->token = token;
        }
        board->state = menu.mode | menu.applied << 8 | menu.failed << 16;
        develop_row();
    }
}
