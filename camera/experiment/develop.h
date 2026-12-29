// X-E2 4.11 emulator only. Core 1 develops stills from capture RAM or from
// pending photographs on the card (store.h). Fuji's hardware makes the JPEG.
// Without it, or if it fails, core 1 works it out itself.
#include "../media/photo.h"
#include "../media/baseline.h"
#include "../xe2/develop.h"
#include "../xe2/processor.h"
#include "../xe2/film.h"
#define TRACE(n) REG(0x40395400u + 4 * (n))
// TRACE 23 counts the JPEGs from Fuji's hardware. 24 is the longest one it may make, without
// its tags. 0 is for its own limit, 1 for none at all.

// RAM that Fuji leaves alone, also for its own photos and bursts. Alone, Kaizen has twice as much: all behind the
// place where the image hardware puts a picture.
#ifdef KZ_XE2_COLD
enum { SHOT_MOST = 8, SHOT_AT = 0x8b00000 };
_Static_assert(SHOT_AT >= PROCESSOR_PICTURE + KZ_PHOTO_W * KZ_PHOTO_H * 2, "the picture has its place");
#else
enum { SHOT_MOST = 4, SHOT_AT = 0x14000000 };
#endif
// Round each DNG up to 32 KiB. The remaining RAM holds the native scanlines.
enum { SHOT_STEP = 0x20b8000, SHOT_JPEG = SHOT_AT + SHOT_MOST * SHOT_STEP,
       JPEG_STEP = 0xb00000, SHOT_LINES = SHOT_JPEG + SHOT_MOST * JPEG_STEP, SHOT_END = 0x1f100000,
       RESTART_UNITS = 6 };
struct film_input { int16_t l[KZ_PHOTO_W], b[KZ_PHOTO_W / 2], r[KZ_PHOTO_W / 2]; };
struct sample_lines {
    struct film film;
    struct film_input input[FILM_AHEAD + 2];  // previous, current and lookahead for the outer glow
    int16_t luma[8][KZ_PHOTO_W], blue[8][KZ_PHOTO_W / 2], red[8][KZ_PHOTO_W / 2];
};
_Static_assert(SHOT_STEP >= KZ_DNG_BYTES && SHOT_LINES + sizeof(struct sample_lines) <= SHOT_END, "stills in RAM");

_Static_assert((KZ_RAW_TOP + KZ_CROP_Y) % 6 == 0 && KZ_CROP_X % 6 == 0, "develop_cell() and develop_row() need that");

enum still_failure { STILL_FINE, STILL_BUSY, STILL_UNKNOWN, STILL_COMMAND, STILL_NO_FRAME, STILL_CARD, STILL_SHUTTER, STILL_CRASH };
enum shot_source { DIRECT, MOSAIC_QUEUE, JPEG_QUEUE, DNG_QUEUE };
enum shot_state { SHOT_NONE, SHOT_STAGE, SHOT_LOADING, SHOT_TAKEN, SHOT_READY, SHOT_FAILED, SHOT_STORED /* Review may still show it from here */ };
struct shot {
    uint32_t state, order;      // enum shot_state and a unique sequence for each use of a slot
    uint32_t seed, queued;      // original capture sequence and enum shot_source
    uint32_t files;             // as in kz_preferences
    uint32_t repaired, preview, rows;   // done so far
    uint32_t marker;             // APP15 offset, also the start of the final JPEG tables
    uint32_t coarse, bytes;     // the JPEG
    uint32_t number, stored;    // on the card, once that begins, and which files: 1 the JPEG, 2 the DNG
    uint8_t date[6];
    struct kz_dng photo;
};
// Both cores use this past their caches. Whole cache lines, so that nothing else is in them.
static struct shots {
    struct shot each[SHOT_MOST];
    uint32_t stop, taken, serial, per_ms;
    uint32_t shooting, parked, restart; // core 0 requests priority, core 1 yields, Fuji invalidates the frame
} __attribute__((aligned(32))) shots_memory;
#define SHOTS ((volatile struct shots *)((uint32_t)&shots_memory | 0x40000000u))

// Whoever develops has this in its cache, and writes it back before another core goes on.
static struct developer {
    struct kz_encoder encoder;
    struct kz_develop light;
    uint16_t gains[3];
    uint32_t order;             // of the still that `light` and `gains` are for
    uint32_t picture;           // and of the one that PROCESSOR_PICTURE is of, or 0
    uint32_t next_row, to;      // paused filter owns its input pixels and SHOT_LINES
    bool unrepaired, failed;    // has it ever left us without a repair, or without a picture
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
    for (unsigned i = 0; i < SHOT_MOST; i++) n += SHOTS->each[i].state != SHOT_NONE && SHOTS->each[i].state != SHOT_STORED;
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

// What the factory measured in this camera. Fuji's software has it in RAM.
static const uint8_t *factory_data(void)
{
    uint32_t at = REG(0xbfd92c) & ~PAST_CACHE(0);
    return at & 3 || at - 0x1800000 >= 0x1800000 ? NULL : (const uint8_t *)PAST_CACHE(at);
}

static bool develop_may(bool failed) { return !failed && TRACE(24) != 1 && !processor_taken(); }

// Before anything is made of a still, in place.
static void develop_repair(uint32_t raw, const struct kz_dng *photo)
{
    struct repair plan[REPAIR_LISTS];
    const uint8_t *factory = factory_data();
    if (!factory) return;
    unsigned n = repair_plan(factory, photo, processor_step(photo->iso), plan);
    for (unsigned i = 0; i < n; i++) {
        if (develop_may(developer.unrepaired)) {
            if (processor_repair(raw + KZ_DNG_RAW, plan + i, SHOTS->per_ms)) continue;
            developer.unrepaired = true;
        }
        repair_samples((uint16_t *)(raw + KZ_DNG_RAW), plan + i);
    }
}

// The whole picture from Fuji's hardware, and from that a small one at `room`, which becomes the preview. Much faster than
// the software below.
static bool develop_picture(uint32_t raw, const struct kz_dng *photo, uint32_t room)
{
    if (!develop_may(developer.failed)) return false;
    developer.picture = 0;
    develop_flush();
    if (!processor_develop(raw + KZ_DNG_RAW, photo, SHOTS->per_ms) ||
        !processor_shrink(PROCESSOR_PICTURE, PROCESSOR_PITCH, KZ_PHOTO_W, KZ_PHOTO_H, room, KZ_PREVIEW_W, KZ_PREVIEW_W, KZ_PREVIEW_H, SHOTS->per_ms)) {
        developer.failed = true;
        return false;
    }
    const uint32_t *from = (const uint32_t *)PAST_CACHE(room);
    uint8_t *out = (uint8_t *)(raw + KZ_DNG_HEADER);
    for (unsigned i = 0; i < KZ_PREVIEW_W * KZ_PREVIEW_H / 2; i++, out += 6) processor_colors(*from++, out);
    return true;
}

// Only core 1 touches the filter state. A new capture can interrupt it at a
// row boundary. The shot remains SHOT_TAKEN until its JPEG is complete.
static bool film_yield(void)
{
    if (!SHOTS->shooting && !SHOTS->stop) return false;
    SHOTS->parked = 1;
    return true;
}

static uint32_t encode_picture(struct kz_frame f, uint32_t from, unsigned pitch, uint32_t file,
                               uint32_t to, uint32_t coarse, bool final)
{
    volatile uint8_t *seam = (volatile uint8_t *)PAST_CACHE(to - 2);
    uint8_t quantizers[2][64], kept[2];
    uint32_t room = file + JPEG_STEP - to, most = TRACE(24) ? TRACE(24) : PROCESSOR_ROOM;
    int32_t bytes = 0;
    develop_flush();
    for (unsigned i = 0; i < 2; i++) kept[i] = seam[i];
    for (; !bytes && coarse <= KZ_ENCODE_COARSEST; coarse++) {
        for (unsigned i = 0; i < 2; i++) kz_encode_quantizers(quantizers[i], i, coarse);
        bytes = processor_encode(f, from, pitch, to - 2, room > most ? most : room, quantizers, SHOTS->per_ms);
    }
    for (unsigned i = 0; i < 2; i++) seam[i] = kept[i];
    barrier();
    // Whatever it says, a file ends with its mark.
    if (bytes > 4 && (seam[bytes - 2] != 0xff || seam[bytes - 1] != 0xd9)) bytes = -1;
    if (bytes < 0) developer.failed = true;
    if (bytes <= 4) return 0;
    if (final) TRACE(23)++;
    return to - 2 + (uint32_t)bytes - file;
}

// The JPEG behind the tags that end at `to`, or 0 for fallback or a pause.
// The first two bytes of the hardware's file fall on the last two of the tags.
static uint32_t develop_hardware(uint32_t raw, const struct kz_dng *photo, uint32_t order, uint32_t file, uint32_t to, uint32_t coarse, bool jpeg)
{
    if (!develop_may(developer.failed)) {
        developer.next_row = developer.picture = 0;
        TRACE(35) = 0;
        return 0;
    }
    struct kz_frame f = kz_frame(photo->frame);
    unsigned x = (KZ_PHOTO_W - f.w) / 2, y = (KZ_PHOTO_H - f.h) / 2;
    unsigned pitch = jpeg ? f.w : PROCESSOR_PITCH;
    uint32_t from = jpeg ? raw + KZ_DNG_RAW : PROCESSOR_PICTURE + 2 * (y * pitch + x);
    if (!jpeg && developer.picture != order && !processor_develop(raw + KZ_DNG_RAW, photo, SHOTS->per_ms)) {
        developer.failed = true;
        return 0;
    }
    developer.picture = 0;
#ifndef KZ_ROUNDTRIP
    {
        uint32_t *p = (uint32_t *)from;
        struct film *film = &((struct sample_lines *)SHOT_LINES)->film;
        unsigned start = developer.next_row;
        if (!start) {
            // Full color correction, until a held burst takes more than a quarter of the slots.
            film_chroma(p, pitch / 2, f.w, f.h, SHOTS->shooting && shot_count() > SHOT_MOST / 4);
            if (film->strength) film_protect(film, p, pitch / 2, f.w, f.h);
        }
        p += start * (pitch / 2);
        // The last completed row already loaded through start + FILM_AHEAD - 1.
        unsigned next = start ? start + FILM_AHEAD : 0;
        for (unsigned i = start; i < f.h; i++, p += pitch / 2) {
            if (film->strength) {
                if (!(i & 7)) {
                    TRACE(35) = i;  // active row and number of mid-frame pauses for emulator checks
                    if (i && film_yield()) {
                        TRACE(36)++;
                        developer.picture = order;
                        developer.next_row = i;
                        developer.to = to;
                        return 0;
                    }
                }
                for (; next < f.h && next <= i + FILM_AHEAD; next++)
                    film_source(film, next, f.w, p + (next - i) * (pitch / 2), NULL, NULL);
                film_line(film, i, f.h);
            }
            film_packed(film, p, y + i, f.w);
        }
        develop_flush();
    }
    developer.next_row = 0;
    TRACE(35) = 0;
#else
    (void)order;
#endif
    return encode_picture(f, from, pitch, file, to, coarse, true);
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

// A step of the oldest still that needs one. The one whose picture is there comes first, and then the previews: with its
// preview a still is a complete DNG, which Review can show. False if nothing is left.
static bool develop_next(void)
{
    int slot = -1, there = -1;
    for (int i = 0; i < SHOT_MOST; i++) {
        volatile struct shot *s = &SHOTS->each[i];
        if (s->state != SHOT_TAKEN) continue;
        // A partial software JPEG also owns the line buffers and encoder.
        if (s->order == developer.picture || (s->rows && looks[s->photo.look].halation)) there = i;
        if (s->preview < KZ_PREVIEW_H && (slot < 0 || (int32_t)(s->order - SHOTS->each[slot].order) < 0)) slot = i;
    }
    if (there >= 0) slot = there;
    if (slot < 0) slot = shot_oldest(SHOT_TAKEN);
    if (slot < 0) return false;
    volatile struct shot *s = &SHOTS->each[slot];
    if (s->queued && film_yield()) return false;
    struct kz_dng photo = s->photo;
    uint32_t raw = shot_raw(slot), file = shot_jpeg(slot);
    if (s->queued != JPEG_QUEUE && developer.order != s->order) {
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
        uint32_t done = s->preview;
        if (!done && develop_picture(raw, &photo, file)) {
            developer.picture = s->order;
            done = KZ_PREVIEW_H;
        } else develop_preview(raw, done++, photo.look);
        if (done == KZ_PREVIEW_H) {
            kz_dng_header((uint8_t *)raw, &photo);
            for (uint32_t at = KZ_DNG_HEADER + 3 * KZ_PREVIEW_W * KZ_PREVIEW_H; at < KZ_DNG_RAW; at += 4)
                *(uint32_t *)(raw + at) = 0;        /* whatever the RAM had there stays out of the file */
            develop_flush();
        }
        s->preview = done;
        return true;
    }
    struct sample_lines *lines = (struct sample_lines *)SHOT_LINES;
    uint8_t *end = (uint8_t *)(file + JPEG_STEP);
    if (s->files == 1) {
        s->state = SHOT_READY;
        return true;
    }
    unsigned strength = looks[photo.look].halation;
    if (strength && film_yield()) return false;
    struct kz_frame f = kz_frame(photo.frame);
    if (!s->rows) {
        uint8_t *to = (uint8_t *)developer.to;
        if (!developer.next_row) {
            to = s->queued == JPEG_QUEUE ? (uint8_t *)(file + s->marker) :
                 kz_photo_exif((uint8_t *)file, end, &photo, (const uint8_t *)raw + KZ_DNG_HEADER,
                               &developer.encoder, lines->luma[0]);
            uint32_t seed = s->seed;
            for (unsigned i = 0; i < 6; i++) seed = seed * 257 + s->date[i];
            film_start(&lines->film, photo.iso, seed, strength);
        }
        s->bytes = to ? develop_hardware(raw, &photo, s->order, file, (uint32_t)to, s->coarse, s->queued == JPEG_QUEUE) : 0;
        if (SHOTS->parked) return false;
        if (s->bytes) {
            s->state = SHOT_READY;
            return true;
        }
        if (s->queued == JPEG_QUEUE) {
            s->state = SHOT_FAILED;        // never interpret decoded YCbCr as a sensor mosaic
            return true;
        }
        if (lines->film.strength) film_reset(&lines->film);
        if (!to || !kz_encode_start(&developer.encoder, to, end, f.w, f.h, s->coarse, RESTART_UNITS)) {
            s->files = 1;                   // the DNG has everything too
            return true;
        }
    }
    unsigned top = (KZ_PHOTO_H - f.h) / 2, x = (KZ_PHOTO_W - f.w) / 2;
    unsigned ahead = lines->film.strength ? FILM_AHEAD : 1;
    for (unsigned i = 0; i < 8; i++) {
        unsigned row = 8 * s->rows + i;
        for (unsigned j = row ? row + ahead : 0; j < f.h && j <= row + ahead; j++) {
            unsigned y = KZ_CROP_Y + top + j;
            const uint16_t *in = (const uint16_t *)(raw + KZ_DNG_RAW) + y * KZ_RAW_W + KZ_CROP_X + x;
            struct film_input *line = &lines->input[j % (FILM_AHEAD + 2)];
            develop_row(&developer.light, in, KZ_RAW_W, KZ_RAW_TOP + y, f.w, line->l, line->b, line->r);
            if (lines->film.strength) film_source(&lines->film, j, f.w, NULL, line->l, line->r);
        }
        struct film_input *line = &lines->input[row % (FILM_AHEAD + 2)];
        struct film_input *up = row ? &lines->input[(row - 1) % (FILM_AHEAD + 2)] : line;
        struct film_input *down = row + 1 < f.h ? &lines->input[(row + 1) % (FILM_AHEAD + 2)] : line;
        for (unsigned k = 0; k < f.w; k++) lines->luma[i][k] = line->l[k];
        for (unsigned k = 0; k < f.w / 2; k++) {
            lines->blue[i][k] = (up->b[k] + 2 * line->b[k] + down->b[k] + 2) >> 2;
            lines->red[i][k] = (up->r[k] + 2 * line->r[k] + down->r[k] + 2) >> 2;
        }
        if (lines->film.strength) film_line(&lines->film, row, f.h);
        film_planar(&lines->film, lines->luma[i], lines->blue[i], lines->red[i], top + row, f.w);
    }
    if (!kz_encode_row(&developer.encoder, lines->luma[0], lines->blue[0], lines->red[0], KZ_PHOTO_W, KZ_PHOTO_W / 2)) {
        s->rows = 0;                        // too long: again with coarser steps
        if (++s->coarse > KZ_ENCODE_COARSEST) s->files = 1;
        return true;
    }
    if (++s->rows == f.h / 8) {
        s->bytes = (uint32_t)(kz_encode_end(&developer.encoder) - (uint8_t *)file);
        develop_flush();
        s->state = SHOT_READY;
    }
    return true;
}
