// X-E2 4.11 emulator only. Both Fuji cores are parked during these reads.
#include "../media/jpeg.h"
#define SD(o) REG(0xfff50000u + (o))
#define SD16(o) (*(volatile uint16_t *)(0xfff50000u + (o)))
enum { AHEAD_MOST = 64, CARD_SECTORS = 16777216 };
static struct kz_card album;
static struct kz_decoder decoder;
// Sectors in the order of the card. One at first, then twice as many each time the
// reads go on where they ended. The host writes past the cache, so it is read past it.
static struct { uint32_t first, count; } ahead;
static uint32_t ahead_data[AHEAD_MOST][128] __attribute__((aligned(4096)));
// The JPEG that Fuji's hardware has opened, in a place for a still that is free, and its size.
// Review can go from the whole picture to 100 % and back without the card.
static struct { uint32_t place, w, h; uint16_t index; unsigned failures; } whole;
enum { WHOLE_SMALL = 0x2000000 /* from the start of the place, the size of the screen */, WHOLE_RUN = 512 };
_Static_assert(WHOLE_SMALL + SCREEN * 2 <= SHOT_STEP, "both fit in the place");
// TRACE 25 counts the JPEGs that it opened.

static void preview_ready(void)
{
    TRACE(9) = TRACE(8);
}

// Frees the host's command and data lines, then has the card stop sending.
static void playback_reset(struct ui *u)
{
    uint32_t start = tick(u->clock);
    uint16_t timeout = SD16(0x2e);
    SD16(0x2e) = timeout | 0x600;
    while ((SD16(0x2e) & 0x600) && tick(u->clock) - start < 10) {}
    SD16(0x2e) = timeout;
    SD(0x30) = 0xffffffff;
    SD(8) = 0;
    SD(12) = 0x0cdb0000;                                    // CMD12
    while (!(SD(0x30) & 0xffff8001) && tick(u->clock) - start < 20) {}
    SD(0x30) = 0xffffffff;
}

// As Fuji's own driver reads: DMA that stops at every 4 KB until its address is written again.
static bool playback_fetch(struct ui *u, uint32_t lba, uint32_t count, uint32_t to)
{
    enum { DONE = 2, STEP = 8, FAILED = 0xffff8000 };
    TRACE(4) = SD(0x24);
    TRACE(5) = SD(0x30);
    TRACE(6) = SD16(0x2c);
    uint16_t clock = SD16(0x2c);
    if ((SD(0x24) & 3) || SD(0x30) || (clock & 3) != 3) return false;
    if (!(clock & 4)) SD16(0x2c) = clock | 4;
    uint32_t addr = SD(0), block = SD(4), arg = SD(8), enable = SD(0x34), irq = SD(0x38);
    SD(0x38) = 0;
    SD(0x34) = 0x01ff000b;
    SD(0) = to;
    SD(4) = count << 16 | 0x200;
    SD(8) = lba;
    barrier();
    SD(12) = count > 1 ? 0x123a0037 : 0x113a0011;           // CMD18 with CMD12 at the end, or CMD17
    uint32_t status, start = tick(u->clock);
    do {
        status = SD(0x30);
        if ((status & (FAILED | DONE | STEP)) == STEP) {
            uint32_t next = SD(0);
            SD(0x30) = STEP;
            SD(0) = next;
            status = 0;
        }
        if (u->views.view != KZ_LIVE) ui_dial(u);
    } while (!(status & (FAILED | DONE)) && tick(u->clock) - start < 500);
    TRACE(7) = status;
    bool ok = (status & (FAILED | DONE)) == DONE;
    if (!ok) playback_reset(u);
    SD(0x30) = status;
    SD(0) = addr;
    SD(4) = block;
    SD(8) = arg;
    SD(0x34) = enable;
    SD(0x38) = irq;
    if (!(clock & 4)) SD16(0x2c) = clock;
    barrier();
    return ok;
}

// Is there something to do for the main loop?
static bool playback_wanted(struct ui *u)
{
    uint32_t buttons = ui_buttons();
    if (u->shutter || (buttons & 12)) {
        u->shutter = true;
        return true;
    }
    // Observe releases during a long decode so two presses of OK remain distinct.
    // A new stable press or dial click yields to the normal input loop.
    if (u->views.view != KZ_LIVE) {
        ui_dial(u);
        if (buttons != u->candidate) {
            u->candidate = buttons;
            u->since = tick(u->clock);
        } else if (tick(u->clock) - u->since >= 8) {
            u->held &= buttons;
            if (buttons & ~u->held) u->redraw = true;
        }
        if (u->clicks || u->redraw) return true;
    }
    return false;
}

static bool playback_sector(void *device, uint32_t lba, uint8_t *dst)
{
    struct ui *u = device;
    if (playback_wanted(u)) return false;
    if (lba - ahead.first >= ahead.count) {
        uint32_t count = ahead.count && lba == ahead.first + ahead.count ? 2 * ahead.count : 1;
        if (count > AHEAD_MOST) count = AHEAD_MOST;
        if (count > CARD_SECTORS - lba) count = 1;
        ahead.count = 0;
        if (!playback_fetch(u, lba, count, (uint32_t)ahead_data)) return false;
        ahead.first = lba;
        ahead.count = count;
    }
    TRACE(8)++;
    struct eight { uint32_t words[8]; };                    // one burst on the bus each
    const struct eight *from = (const struct eight *)((uint32_t)ahead_data[lba - ahead.first] | 0x40000000u);
    if ((uint32_t)dst & 3)
        for (unsigned i = 0; i < 512; i++) dst[i] = ((const uint8_t *)from)[i];
    else
        for (unsigned i = 0; i < 16; i++) ((struct eight *)dst)[i] = from[i];
    return true;
}

static bool playback_run(void *device, uint32_t lba, uint32_t count, uint8_t *to)
{
    if (count > CARD_SECTORS || lba > CARD_SECTORS - count) return false;
    while (count) {
        uint32_t now = count < WHOLE_RUN ? count : WHOLE_RUN;
        if (playback_wanted(device) || !playback_fetch(device, lba, now, (uint32_t)to & ~PAST_CACHE(0))) return false;
        lba += now;
        to += now * KZ_SECTOR;
        count -= now;
    }
    return true;
}

static uint32_t whole_level(int v)
{
    uint32_t to;
    __asm__("usat %0, #8, %1" : "=r"(to) : "r"(v));
    return to;
}

// The open JPEG on the screen, or its middle. It goes there in bytes R G B and one more.
static bool whole_draw(struct ui *u, const struct kz_image *tile)
{
    uint32_t from = whole.place, pitch = whole.w;
    struct kz_image fit = kz_fit(*tile, whole.w, whole.h);
    if (tile->detail) from += ((whole.h - H) / 2 * pitch + (whole.w - W) / 2) * 2;
    else {
        from += WHOLE_SMALL;
        pitch = W;
        if (!processor_shrink(whole.place, whole.w, whole.h, from, W, fit.w, fit.h, u->clock->per_ms)) return false;
    }
    kz_place((uint32_t *)u->panel, tile, whole.w, whole.h, 0xff);
    uint32_t *to = (uint32_t *)u->panel + fit.y * W + fit.x;
    for (unsigned y = 0; y < fit.h; y++, from += pitch * 2, to += W - fit.w) {
        const struct eight { uint32_t words[8]; } *line = (const struct eight *)PAST_CACHE(from);
        for (unsigned x = 0; x < fit.w / 16u; x++) {
            struct eight some = line[x];
            for (unsigned i = 0; i < 8; i++) {
                uint32_t two = some.words[i];
                int blue = (int)(two >> 16 & 255) - 128, red = (int)(two >> 24) - 128;
                int r = (5743 * red + 2048) >> 12, g = (1410 * blue + 2925 * red + 2048) >> 12, b = (7258 * blue + 2048) >> 12;
                for (unsigned j = 0; j < 2; j++, two >>= 8) {
                    int l = two & 255;
                    *to++ = 0xff | whole_level(l + b) << 8 | whole_level(l - g) << 16 | whole_level(l + r) << 24;
                }
            }
        }
    }
    return true;
}

// From the card to RAM, then into pixels. Core 1 has to leave the hardware alone meanwhile.
// It goes on when the main loop asks it to.
static bool whole_open(struct kz_decoder *d, struct kz_stream *s)
{
    struct ui *u = s->card->device;
    int slot = shot_free();
    whole.place = 0;
    if (slot < 0 || s->memory || whole.failures > 1 || TRACE(24) == 1) return false;
    uint32_t place = shot_raw((unsigned)slot), bytes = s->remaining;
    develop_flush();                                        // nothing of these places may be written back later
    uint8_t *file = kz_load(s, (uint8_t *)PAST_CACHE(shot_jpeg((unsigned)slot) + 4096), JPEG_STEP - 4096, playback_run);
    uint32_t off = (uint32_t)file & 127;                    // Fuji gives the decoder nothing less even
    if (!file || off & 3) return false;
    if (off) {                                              // the preview of a RAF
        uint32_t *to = (uint32_t *)(file - off);
        for (uint32_t i = 0; i < bytes; i += 4) to[i / 4] = to[(i + off) / 4];
        file -= off;
    }
    // Only what Fuji's cameras make: 4:2:2, in whole blocks.
    struct kz_stream memory = { .card = s->card, .memory = file, .pos = KZ_SECTOR, .remaining = bytes };
    struct kz_jpeg *j = &d->jpeg;
    if (!kz_jpeg_open(j, &memory) || j->parts != 3 || j->across != 2 || j->down != 1 || (j->width & 15) ||
        (j->height & 7) || j->width < W || j->height < H || (uint32_t)j->width * j->height * 2 > WHOLE_SMALL) return false;
    uint32_t w = j->width, h = j->height, plan[3];
    struct kz_image fit = kz_fit((struct kz_image){.w = W, .h = H}, w, h);
    if (!fit.h || !fit.w || (fit.w & 15) || w * scaler_lines(h, fit.h) * 2 > WHOLE_SMALL ||
        !scaler_plan(w, scaler_lines(h, fit.h), fit.w, scaler_blocks(fit.h), plan) || !develop_pause(u->clock->per_ms) || processor_taken()) return false;
    whole.failures++;
    if (!processor_decode((uint32_t)file & ~PAST_CACHE(0), bytes, place, w * h * 2, u->clock->per_ms)) return false;
    whole.place = place;
    whole.w = w;
    whole.h = h;
    whole.index = d->tile->index;
    if (!whole_draw(u, d->tile)) {
        whole.place = 0;
        return false;
    }
    whole.failures = 0;
    TRACE(25)++;
    return true;
}

static bool playback_photo(struct ui *u, const struct kz_image *tile)
{
    return (whole.place && whole.index == tile->index && develop_pause(u->clock->per_ms) && whole_draw(u, tile)) ||
           kz_panel_photo(&decoder, &album, tile, (uint32_t *)u->panel, preview_ready, whole_open);
}

static bool playback_key(struct ui *u, enum kz_control key)
{
    bool scan = key == KZ_PLAY && u->views.view == KZ_LIVE && u->menu.mode == KZ_SHOOTING;
    if (!kz_navigate(&u->views, &u->menu, key, album.count)) return false;
    u->scan = scan;
    u->redraw = true;
    if (u->views.view == KZ_LIVE) {
        for (int i = 0; i < STRIP_Y * W; i++) u->panel[i] = 0;
        u->strip.valid = false;
        TRACE(0) = 0;
    }
    return true;
}

// Stills that are not stored yet, from RAM as DNGs. Each is one as soon as it has its preview.
static void playback_waiting(struct ui *u)
{
    uint32_t start = tick(u->clock), last = 0;
    for (;;) {
        int next = -1;
        for (int i = 0; i < SHOT_MOST; i++)
            if (SHOTS->each[i].state != SHOT_NONE && SHOTS->each[i].order > last &&
                (next < 0 || SHOTS->each[i].order < SHOTS->each[next].order)) next = i;
        if (next < 0) return;
        while (SHOTS->each[next].preview < KZ_PREVIEW_H)
            if (tick(u->clock) - start > 3000) return;
        last = SHOTS->each[next].order;
        kz_add(&album, (const uint8_t *)(shot_raw((unsigned)next) | 0x40000000u), KZ_DNG_BYTES, KZ_DNG);
    }
}

static void playback_service(struct ui *u)
{
    if (!u->redraw || u->views.view == KZ_LIVE) return;
    u->redraw = false;
    TRACE(0) = 100 + u->views.view;
    ahead.count = 0;                                        // Fuji may have written since
    if (u->scan) {
        TRACE(8) = TRACE(9) = 0;
        u->scan = false;
        whole.place = 0;
        if (!kz_scan(&album, playback_sector, u, CARD_SECTORS)) {
            if (u->shutter) return;
            album.count = 0;
            u->views.error = KZ_CARD_FAILED;
        } else playback_waiting(u);
        u->views.count = album.count;
    }
    uint32_t *screen = (uint32_t *)u->panel;
    bool photo = u->views.count && (u->views.view == KZ_PHOTO || u->views.view == KZ_DETAIL);
    if (!photo)
        for (unsigned i = 0; i < SCREEN; i++) screen[i] = 0xff000000u;
    struct kz_image tile;
    for (unsigned i = 0; kz_image_at(&u->views, i, &tile); i++) {
        bool ok = photo ? playback_photo(u, &tile) :
                          kz_decode(&decoder, &album, &tile, screen);
        if (!ok) {
            if (u->shutter || u->clicks || u->redraw) return;
            photo = false;
            for (unsigned j = 0; j < SCREEN; j++) screen[j] = 0xff000000u;
            u->views.error = KZ_PHOTO_FAILED;
            break;
        }
    }
    if (!photo) {
        const struct kz_surface out = {screen, SCREEN, W, H, W};
        kz_draw_view(&u->views, &out);
        for (unsigned i = 0; i < SCREEN; i++) screen[i] = __builtin_bswap32(screen[i]);
    }
    TRACE(1) = u->views.error;
    TRACE(2) = album.count;
    TRACE(3) = u->views.kept.files;
    TRACE(0) = u->views.view;
}
