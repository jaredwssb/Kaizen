// X-E2 4.11 emulator only. Kaizen's stills wait in RAM until they are developed
// and stored. Core 1, which has nothing else to do while Fuji is paused, does that,
// so live view and the buttons never wait and the next still can follow. Fuji's own
// hardware makes the JPEG. Without it, or if it fails, core 1 works it out itself.
#include "../media/photo.h"
#include "../xe2/develop.h"
#include "../xe2/processor.h"
#define TRACE(n) REG(0x40395400u + 4 * (n))
// TRACE 23 counts the JPEGs from Fuji's hardware. 24 is the longest one it may make, without
// its tags. 0 is for its own limit, 1 for none at all.

// RAM that Fuji leaves alone, also for its own photos and bursts.
enum { SHOT_MOST = 4, SHOT_AT = 0x14000000, SHOT_STEP = 0x2100000, SHOT_JPEG = SHOT_AT + SHOT_MOST * SHOT_STEP,
       JPEG_STEP = 0xb00000, SHOT_LINES = SHOT_JPEG + SHOT_MOST * JPEG_STEP, SHOT_END = 0x1f100000,
       UNIT_ROWS = KZ_PHOTO_H / 8, RESTART_UNITS = 6 };
struct sample_lines { int16_t luma[8][KZ_PHOTO_W], blue[8][KZ_PHOTO_W / 2], red[8][KZ_PHOTO_W / 2]; };
_Static_assert(SHOT_STEP >= KZ_DNG_BYTES && SHOT_LINES + sizeof(struct sample_lines) <= SHOT_END, "stills in RAM");
_Static_assert(KZ_PHOTO_W / 16 % RESTART_UNITS == 0, "each row of units starts with a mark");
_Static_assert((KZ_RAW_TOP + KZ_CROP_Y) % 6 == 0 && KZ_CROP_X % 6 == 0, "develop_cell() and develop_row() need that");

enum shot_state { SHOT_NONE, SHOT_TAKEN, SHOT_READY };
struct shot {
    uint32_t state, order;      // enum shot_state; from 1 up in the order they were taken
    uint32_t files;             // as in kz_preferences
    uint32_t repaired, preview, rows;   // done so far
    uint32_t coarse, bytes;     // the JPEG
    struct kz_dng photo;
};
// Both cores use this past their caches. Whole cache lines, so that nothing else is in them.
static struct shots { struct shot each[SHOT_MOST]; uint32_t stop, taken, per_ms; } __attribute__((aligned(32))) shots_memory;
#define SHOTS ((volatile struct shots *)((uint32_t)&shots_memory | 0x40000000u))

// Whoever develops has this in its cache, and writes it back before another core goes on.
static struct developer {
    struct kz_encoder encoder;
    struct kz_develop light;
    uint16_t gains[3];
    uint32_t order;             // of the still that `light` and `gains` are for
    bool hardware;              // may it be used now
    bool unrepaired, failed;    // has it ever left us without a repair, or without a picture
    uint32_t stack[2048];
} __attribute__((aligned(32))) developer;

static uint32_t shot_raw(unsigned slot) { return SHOT_AT + slot * SHOT_STEP; }
static uint32_t shot_jpeg(unsigned slot) { return SHOT_JPEG + slot * JPEG_STEP; }

static int shot_oldest(enum shot_state state)
{
    int found = -1;
    for (int i = 0; i < SHOT_MOST; i++)
        if (SHOTS->each[i].state == state &&
            (found < 0 || (int32_t)(SHOTS->each[i].order - SHOTS->each[found].order) < 0)) found = i;
    return found;
}
static unsigned shot_count(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < SHOT_MOST; i++) n += SHOTS->each[i].state != SHOT_NONE;
    return n;
}
static int shot_free(void)
{
    for (int i = 0; i < SHOT_MOST; i++)
        if (SHOTS->each[i].state == SHOT_NONE) return i;
    return -1;
}

// Write back and forget everything in this core's data cache.
static void develop_flush(void)
{
    uint32_t size;
    __asm__ volatile("dsb\n mcr p15, 2, %1, c0, c0, 0\n isb\n mrc p15, 1, %0, c0, c0, 0" : "=r"(size) : "r"(0) : "memory");
    uint32_t ways = size >> 3 & 0x3ff, sets = size >> 13 & 0x7fff, line = (size & 7) + 4;
    uint32_t shift = ways ? (uint32_t)__builtin_clz(ways) : 0;
    for (uint32_t way = 0; way <= ways; way++)
        for (uint32_t set = 0; set <= sets; set++)
            __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(way << shift | set << line) : "memory");
    __asm__ volatile("dsb" ::: "memory");
}

static bool develop_may(bool failed) { return developer.hardware && !failed && TRACE(24) != 1 && !processor_taken(); }

// Before anything is made of a still, in place.
static void develop_repair(uint32_t raw, const struct kz_dng *photo)
{
    struct repair plan[REPAIR_LISTS];
    uint32_t factory = REG(0xbfd92c) & ~PAST_CACHE(0);  // Fuji's pointer to its calibration data
    if (factory & 3 || factory - 0x1800000 >= 0x1800000) return;
    unsigned n = repair_plan((const uint8_t *)PAST_CACHE(factory), photo, processor_step(photo->iso), plan);
    for (unsigned i = 0; i < n; i++) {
        if (develop_may(developer.unrepaired)) {
            if (processor_repair(raw + KZ_DNG_RAW, plan + i, SHOTS->per_ms)) continue;
            developer.unrepaired = true;
        }
        repair_samples((uint16_t *)(raw + KZ_DNG_RAW), plan + i);
    }
}

// The JPEG behind the tags that end at `to`, or 0. Only the first two bytes of the
// hardware's file are in the way: they fall on the last two of the tags.
static uint32_t develop_hardware(uint32_t raw, const struct kz_dng *photo, uint32_t file, uint32_t to, uint32_t coarse)
{
    if (!develop_may(developer.failed)) return 0;
    volatile uint8_t *seam = (volatile uint8_t *)PAST_CACHE(to - 2);
    uint8_t quantizers[2][64], kept[2];
    uint32_t room = file + JPEG_STEP - to, most = TRACE(24) ? TRACE(24) : PROCESSOR_ROOM;
    int32_t bytes = 0;
    develop_flush();
    for (unsigned i = 0; i < 2; i++) kept[i] = seam[i];
    if (!processor_develop(raw + KZ_DNG_RAW, photo, SHOTS->per_ms)) bytes = -1;
    for (; !bytes && coarse <= KZ_ENCODE_COARSEST; coarse++) {
        for (unsigned i = 0; i < 2; i++) kz_encode_quantizers(quantizers[i], i, coarse);
        bytes = processor_encode(to - 2, room > most ? most : room, quantizers, SHOTS->per_ms);
    }
    for (unsigned i = 0; i < 2; i++) seam[i] = kept[i];
    barrier();
    // Whatever it says, a file ends with its mark.
    if (bytes > 4 && (seam[bytes - 2] != 0xff || seam[bytes - 1] != 0xd9)) bytes = -1;
    if (bytes < 0) developer.failed = true;
    if (bytes <= 4) return 0;
    TRACE(23)++;
    return to - 2 + (uint32_t)bytes - file;
}

static void develop_preview(uint32_t raw, unsigned y, unsigned look)
{
    unsigned top = KZ_CROP_Y + 6 * y;
    const uint16_t *in = (const uint16_t *)(raw + KZ_DNG_RAW) + top * KZ_RAW_W + KZ_CROP_X;
    uint8_t *out = (uint8_t *)(raw + KZ_DNG_HEADER) + y * KZ_PREVIEW_W * 3;
    for (unsigned x = 0; x < KZ_PREVIEW_W; x++, in += 6) {
        int rgb[3];
        develop_cell(in, KZ_RAW_W, developer.gains, rgb);
        look_lifted(developer.light.lift, rgb);
        uint32_t pixel = look_pixel(&looks[look], developer.light.curve, rgb);
        for (unsigned j = 0; j < 3; j++) *out++ = (uint8_t)(pixel >> 8 * j);
    }
}

// A few lines of the oldest still that needs them. The previews come first: with its
// preview a still is a complete DNG, which Review can show. False if nothing is left.
static bool develop_next(void)
{
    int slot = -1;
    for (int i = 0; i < SHOT_MOST; i++)
        if (SHOTS->each[i].state == SHOT_TAKEN && SHOTS->each[i].preview < KZ_PREVIEW_H &&
            (slot < 0 || (int32_t)(SHOTS->each[i].order - SHOTS->each[slot].order) < 0)) slot = i;
    if (slot < 0) slot = shot_oldest(SHOT_TAKEN);
    if (slot < 0) return false;
    volatile struct shot *s = &SHOTS->each[slot];
    struct kz_dng photo = s->photo;
    uint32_t raw = shot_raw(slot), file = shot_jpeg(slot);
    if (developer.order != s->order) {
        develop_flush();                    // the sensor's data is new, but not in the cache
        kz_dng_gains(&photo, developer.gains);
        develop_start(&developer.light, &looks[photo.look], photo.stops, developer.gains);
        developer.order = s->order;
    }
    if (!s->repaired) {
        develop_repair(raw, &photo);
        s->repaired = 1;
        return true;
    }
    if (s->preview < KZ_PREVIEW_H) {
        develop_preview(raw, s->preview, photo.look);
        if (s->preview + 1 == KZ_PREVIEW_H) {
            kz_dng_header((uint8_t *)raw, &photo);
            develop_flush();
        }
        s->preview++;
        return true;
    }
    struct sample_lines *lines = (struct sample_lines *)SHOT_LINES;
    uint8_t *end = (uint8_t *)(file + JPEG_STEP);
    if (s->files == 1) {
        s->state = SHOT_READY;
        return true;
    }
    if (!s->rows) {
        uint8_t *to = kz_photo_exif((uint8_t *)file, end, &photo, (const uint8_t *)raw + KZ_DNG_HEADER,
                                    &developer.encoder, lines->luma[0]);
        s->bytes = to ? develop_hardware(raw, &photo, file, (uint32_t)to, s->coarse) : 0;
        if (s->bytes) {
            s->state = SHOT_READY;
            return true;
        }
        if (!to || !kz_encode_start(&developer.encoder, to, end, KZ_PHOTO_W, KZ_PHOTO_H, s->coarse, RESTART_UNITS)) {
            s->files = 1;                   // the DNG has everything too
            return true;
        }
    }
    unsigned y = KZ_CROP_Y + 8 * s->rows;
    const uint16_t *in = (const uint16_t *)(raw + KZ_DNG_RAW) + y * KZ_RAW_W + KZ_CROP_X;
    for (unsigned i = 0; i < 8; i++, in += KZ_RAW_W)
        develop_row(&developer.light, in, KZ_RAW_W, KZ_RAW_TOP + y + i, KZ_PHOTO_W, lines->luma[i], lines->blue[i], lines->red[i]);
    if (!kz_encode_row(&developer.encoder, lines->luma[0], lines->blue[0], lines->red[0], KZ_PHOTO_W, KZ_PHOTO_W / 2)) {
        s->rows = 0;                        // too long: again with coarser steps
        if (++s->coarse > KZ_ENCODE_COARSEST) s->files = 1;
        return true;
    }
    if (++s->rows == UNIT_ROWS) {
        s->bytes = (uint32_t)(kz_encode_end(&developer.encoder) - (uint8_t *)file);
        develop_flush();
        s->state = SHOT_READY;
    }
    return true;
}

// In Kaizen's task with Fuji running, after Kaizen has left for good: what is still
// undeveloped then. Half of the time goes to Fuji.
static void fuji_delay(uint32_t ticks);
static void develop_rest(void)
{
    developer.hardware = false;             // it is Fuji's again
    develop_flush();
    for (bool more = true; more; fuji_delay(1))
        for (uint32_t began = TICKS_CORE0; more && TICKS_CORE0 - began < 10;) more = develop_next();
    develop_flush();
}

// On core 1, with its interrupts off.
static void develop_work(void)
{
    developer.hardware = true;
    develop_flush();
    while (!SHOTS->stop && develop_next()) {}
    develop_flush();
}

static bool develop_busy(void) { return SECOND->work != 0; }

static void develop_service(uint32_t per_ms)
{
    if (develop_busy() || shot_oldest(SHOT_TAKEN) < 0) return;
    SHOTS->stop = 0;
    SHOTS->per_ms = per_ms;
    SECOND->stack = (uint32_t)(developer.stack + sizeof developer.stack / 4);
    barrier();
    SECOND->work = (uint32_t)develop_work;
    barrier();
}

// Before core 1 goes back to Fuji. The work goes on later where it stopped.
static bool develop_pause(uint32_t per_ms)
{
    struct clock c = start_clock(per_ms);
    SHOTS->stop = 1;
    barrier();
    while (develop_busy())
        if (tick(&c) > 1000) return false;
    return true;
}
