// Independent ARM experiment. The board supplies a frozen 12-bit RGB frame
// and asynchronous preview completions. No Fuji task or peripheral is used.
#include "menu.h"
#include "xe2/color.h"

enum { WIDTH = 360, HEIGHT = 240, SLOTS = sizeof looks / sizeof *looks };
_Static_assert((int)SLOTS == (int)KZ_RECIPE_COUNT, "each recipe has a color transform");
#include "tiff.h"

struct devices {
    uint32_t key, completion, success, token, target, state, started, finished, rejected;
    uint32_t generation; // Zero while unavailable. Changes if the input buffer is replaced.
};
static volatile struct devices *const board = (volatile struct devices *)0x30000000;
static const uint16_t (*const sensor)[3] = (const uint16_t (*)[3])0x400000;
static uint8_t *const file = (uint8_t *)0x220000;
static struct kz_menu menu;
static uint8_t curves[SLOTS][1024];

// Only a completed confirmation changes the shooting configuration.
// A frame already being developed owns its original recipe until the last row.
static struct {
    unsigned configured, active, row;
    uint32_t generation;
} camera;

static void configure(void)
{
    camera.configured = menu.committed[KZ_LOOK];
}

enum { BUSY = 1, NO_FRAME, FRAME_CHANGED, UNKNOWN_LOOK };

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
    tiff_header(file);
}

static void develop_row(void)
{
    if (camera.row == HEIGHT) return;
    unsigned slot = camera.active;
    for (unsigned x = 0; x < WIDTH; x++) {
        unsigned i = camera.row * WIDTH + x;
        int scene[3] = {sensor[i][0], sensor[i][1], sensor[i][2]};
        uint32_t rgba = look_pixel(&looks[slot], curves[slot], scene);
        for (unsigned j = 0; j < 3; j++)
            file[PIXELS + 3 * i + j] = (uint8_t)(rgba >> (8 * j));
    }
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
