// X-E2 4.11 emulator only. Both Fuji cores are parked during these reads.
#include "../media/jpeg.h"
#define SD(o) REG(0xfff50000u + (o))
#define SD16(o) (*(volatile uint16_t *)(0xfff50000u + (o)))
#define TRACE(n) REG(0x40395400u + 4 * (n))
static struct kz_card album;
static struct kz_decoder decoder;
static volatile uint8_t dma_sector[512] __attribute__((aligned(512)));

static void preview_ready(void)
{
    TRACE(9) = TRACE(8);
}

static bool playback_sector(void *device, uint32_t lba, uint8_t *dst)
{
    struct ui *u = device;
    uint32_t buttons = ui_buttons();
    if (u->shutter || (buttons & 12)) {
        u->shutter = true;
        return false;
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
        if (u->clicks || u->redraw) return false;
    }
    TRACE(4) = SD(0x24);
    TRACE(5) = SD(0x30);
    TRACE(6) = SD16(0x2c);
    uint16_t clock = SD16(0x2c);
    if ((SD(0x24) & 3) || SD(0x30) || (clock & 3) != 3) return false;
    if (!(clock & 4)) SD16(0x2c) = clock | 4;
    uint32_t addr = SD(0), block = SD(4), arg = SD(8), enable = SD(0x34), irq = SD(0x38);
    SD(0x38) = 0;
    SD(0x34) = 0x01ff0003;
    SD(0) = (uint32_t)dma_sector;
    SD(4) = 0x10200;
    SD(8) = lba;
    SD(12) = 0x113a0011; // CMD17, one 512-byte SDHC block, DMA.
    uint32_t status, start = tick(u->clock);
    do {
        status = SD(0x30);
    } while (!(status & 0xffff8002u) && tick(u->clock) - start < 100);
    TRACE(7) = status;
    TRACE(8)++;
    SD(0x30) = status;
    SD(0) = addr;
    SD(4) = block;
    SD(8) = arg;
    SD(0x34) = enable;
    SD(0x38) = irq;
    if (!(clock & 4)) SD16(0x2c) = clock;
    if ((status & 0xffff8002u) != 2) return false;
    for (unsigned i = 0; i < 512; i++) dst[i] = dma_sector[i];
    return true;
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

static void playback_service(struct ui *u)
{
    if (!u->redraw || u->views.view == KZ_LIVE) return;
    u->redraw = false;
    TRACE(0) = 100 + u->views.view;
    if (u->scan) {
        TRACE(8) = TRACE(9) = 0;
        u->scan = false;
        if (!kz_scan(&album, playback_sector, u, 16777216)) {
            if (u->shutter) return;
            album.count = 0;
            u->views.error = KZ_CARD_FAILED;
        }
        u->views.count = album.count;
    }
    uint32_t *screen = (uint32_t *)u->panel;
    bool photo = u->views.count && (u->views.view == KZ_PHOTO || u->views.view == KZ_DETAIL);
    if (!photo)
        for (unsigned i = 0; i < SCREEN; i++) screen[i] = 0xff000000u;
    struct kz_image tile;
    for (unsigned i = 0; kz_image_at(&u->views, i, &tile); i++) {
        bool ok = photo ? kz_panel_photo(&decoder, &album, &tile, screen, preview_ready) :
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
