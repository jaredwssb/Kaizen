// X-E2 4.11 emulator only. Kaizen's photos go on the card without Fuji's software. Core 1
// stages pending photographs first, then develops and saves photos. Review reads the card on core 0 in between.
#include "../media/calendar.h"
#include "../media/write.h"
#define CARD_IS_IN (!(PORT(12) >> 7 & 1))
#define CARD_IS_LOCKED (PORT(12) >> 6 & 1)
#define SD(o) REG(0xfff50000u + (o))
#define SD16(o) (*(volatile uint16_t *)(0xfff50000u + (o)))
// What Fuji found when it started the card: its address on the bus and its size, and then the
// file system, with the last photo's number.
#define FUJI_CARD_ADDRESS REG(0xc700e0)
#define FUJI_CARD_SECTORS REG(0xc700f4)
#define FUJI_VOLUME REG(0xc6edb0)
enum { VOLUME_TROUBLE = 0x16bd8 /* bits: 0x10 is a locked card, 8 a full one */, VOLUME_LAST = 0x16c56,
       STORE_CHUNK = 2048 /* sectors at once. Review waits for one at most */ };

enum { RECALL_NOT_YET, RECALL_NOTHING, RECALL_DONE };
// Both cores use this past their caches.
static struct store {
    uint32_t wanted, used;          // the card: by core 0, by core 1
    uint32_t storing, leave;        // core 1 is at it. It has to stop where that does no harm
    uint32_t sectors, address, locked, last;
    uint32_t scan;                  // check for pending photographs at the next idle interval
    uint32_t changed;               // since Fuji last looked
    uint32_t notice;                // enum kz_notice, for core 0
    uint8_t date[6];                // when Kaizen's clock was 0
    uint32_t asked, answered;       // to keep the settings, by core 0 and by core 1
    uint32_t generation, erase_generation; // a removal invalidates outstanding operations
    uint32_t erase, erased;         // and to erase the card
    uint32_t recalled;              // RECALL_NOT_YET until core 1 has looked for them
    struct kz_settings settings;    // to keep, or as they were on the card
} __attribute__((aligned(32))) store_memory;
#define STORE ((volatile struct store *)((uint32_t)&store_memory | 0x40000000u))
static uint32_t writer_generation;
static struct kz_writer writer;     // core 1's

// Core 1 gives way: what it does can wait, and nobody waits for it.
static bool card_take(struct clock *c)
{
    uint32_t start = tick(c);
    STORE->wanted++;
    barrier();
    while (STORE->used)
        if (tick(c) - start > 3000) return false;
    return true;
}
static void card_give(void)
{
    barrier();
    STORE->wanted--;
    barrier();
}
static void card_use(void)
{
    for (;;) {
        STORE->used = 1;
        barrier();
        if (!STORE->wanted) return;
        STORE->used = 0;
        barrier();
        while (STORE->wanted) {}
    }
}

// Frees the host's command and data lines, then has the card stop sending or receiving.
static void card_reset(struct clock *c)
{
    uint32_t start = tick(c);
    uint16_t timeout = SD16(0x2e);
    SD16(0x2e) = timeout | 0x600;
    while ((SD16(0x2e) & 0x600) && tick(c) - start < 10) {}
    SD16(0x2e) = timeout;
    SD(0x30) = 0xffffffff;
    SD(8) = 0;
    SD(12) = 0x0cdb0000;                                    // CMD12
    while (!(SD(0x30) & 0xffff8001) && tick(c) - start < 20) {}
    // The card can be busy with what it has got so far, and the host says at its end that this was a transfer.
    while (SD(0x24) & 2 && tick(c) - start < 1000) {}
    SD(0x30) = 0xffffffff;
}

// The card may still be busy with what it got before. CMD13 asks.
static bool card_ready(struct clock *c)
{
    for (uint32_t start = tick(c); tick(c) - start < 1000;) {
        uint32_t status, asked = tick(c);
        SD(8) = STORE->address << 16;
        SD(12) = 0x0d1a0000;
        do status = SD(0x30); while (!(status & 0xffff0001) && tick(c) - asked < 10);
        SD(0x30) = status;
        if (!(status & 0xffff0000) && status & 1 && (SD(0x10) & 0x1f00) == 0x900) return true;
    }
    return false;
}

// As Fuji's own driver does it: DMA that stops at every 4 KB until its address is written again.
// `u` reads the dial meanwhile, if there is one. Writing nothing waits until the card is done.
static bool card_once(struct clock *c, struct ui *u, uint32_t lba, uint32_t count, uint32_t ram, bool write)
{
    enum { DONE = 2, STEP = 8, FAILED = 0xffff8000 };
    if (KZ_MAY < MAY_STORE && write && count) return false;
    uint16_t clock = SD16(0x2c);
#ifdef KZ_XE2_COLD
    SD(0x30) = SD(0x30);                    /* late news of something that failed. Nobody else uses the host */
#endif
    if ((SD(0x24) & 3) || SD(0x30) || (clock & 3) != 3) return false;
    if (!(clock & 4)) SD16(0x2c) = clock | 4;
    uint32_t addr = SD(0), block = SD(4), arg = SD(8), enable = SD(0x34), irq = SD(0x38), status = 0;
    SD(0x38) = 0;
    SD(0x34) = 0x01ff000b;
    if (!count) status = card_ready(c) ? DONE : 0;
    else if (!write || (card_ready(c) && CARD_IS_IN && !CARD_IS_LOCKED && !STORE->locked)) {
        SD(0) = ram | PAST_CACHE(0);
        SD(4) = count << 16 | 0x200;
        SD(8) = lba;
        barrier();
        // CMD25, or CMD18, with CMD12 at the end, or CMD17
        SD(12) = write ? 0x193a0027 : count > 1 ? 0x123a0037 : 0x113a0011;
        uint32_t start = tick(c);
        do {
            status = SD(0x30);
            if ((status & (FAILED | DONE | STEP)) == STEP) {
                uint32_t next = SD(0);
                SD(0x30) = STEP;
                SD(0) = next;
                status = 0;
            }
            if (u) ui_dial(u);
        } while (!(status & (FAILED | DONE)) && tick(c) - start < (write ? 2000 : 500));
    }
    bool ok = (status & (FAILED | DONE)) == DONE;
    if (!ok) card_reset(c);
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
#ifdef KZ_XE2_COLD
static bool card_slower(struct clock *c);       /* cold_card.h */
#else                                           /* the clock is Fuji's */
static bool card_slower(struct clock *c) { return !c; }
#endif
// A bad contact for a moment must not cost a photo. So up to four times, as in Fuji's driver, but not for long
// if there is no answer at all.
static bool card_move(struct clock *c, struct ui *u, uint32_t lba, uint32_t count, uint32_t ram, bool write)
{
    enum { TRIES = 4, PAUSE = 50, LONG = 1000 };
    uint32_t began = tick(c);
    for (unsigned tries = 1;; tries++) {
#ifdef KZ_XE2_COLD
        if (!STORE->sectors || (write && count && (STORE->locked || CARD_IS_LOCKED))) return false;
#endif
        bool there = CARD_IS_IN;
        if (there && card_once(c, u, lba, count, ram, write)) return true;
        if (!(there && card_slower(c)) && (tries >= TRIES || tick(c) - began >= LONG)) return false;
        for (uint32_t failed = tick(c); tick(c) - failed < PAUSE;)
            if (u) ui_dial(u);
        if (!CARD_IS_IN) return false;          /* not just a bounce */
    }
}

// The writer's window is in core 1's cache, the photos are not. Only they are left unfinished.
static bool store_run(struct clock *c, uint32_t sector, uint32_t count, uint32_t ram, bool write)
{
    bool photo = ram >= SHOT_AT;
    if (count > STORE->sectors || sector > STORE->sectors - count) return false;
    if (!photo) develop_flush();
    while (count) {
        uint32_t some = count < STORE_CHUNK ? count : STORE_CHUNK;
        if (photo && STORE->leave) return false;
        card_use();
        STORE->changed |= write;
        // Check after acquiring the bus. A replacement can have the same geometry.
        bool ok = STORE->generation == writer_generation && card_move(c, 0, sector, some, ram, write);
        STORE->used = 0;
        barrier();
        if (!ok) return false;
        sector += some;
        ram += some * KZ_SECTOR;
        count -= some;
    }
    return true;
}
static bool store_read(void *c, uint32_t sector, uint32_t count, uint8_t *to) { return store_run(c, sector, count, (uint32_t)to, false); }
static bool store_write(void *c, uint32_t sector, uint32_t count, const uint8_t *from) { return store_run(c, sector, count, (uint32_t)from, true); }

static void store_open(struct clock *c, volatile const uint8_t *date)
{
    writer_generation = STORE->generation;
    barrier();
    writer.read = store_read;
    writer.write = store_write;
    writer.device = c;
    writer.sectors = STORE->sectors;
    writer.last = STORE->last;
    for (unsigned i = 0; i < 6; i++) writer.date[i] = date[i];
}

// The settings go on the card when they change. If they cannot, they last until the camera is off.
static bool store_settings(void)
{
    uint32_t asked = STORE->asked;
    struct kz_settings s = STORE->settings;
    struct clock c = start_clock(SHOTS->per_ms);
    if (asked == STORE->answered || STORE->leave) return false;
    STORE->storing = 1;
    store_open(&c, STORE->date);
    s.last = (uint16_t)writer.last;
    if (!STORE->locked) kz_keep(&writer, &s);
    STORE->storing = 0;
    STORE->answered = asked;
    barrier();
    return true;
}

// Photos that are still in RAM are not meant. They go on the empty card.
static bool store_erase(void)
{
    uint32_t asked = STORE->erase;
    struct clock c = start_clock(SHOTS->per_ms);
    if (asked == STORE->erased || STORE->leave) return false;
    barrier();
    STORE->storing = 1;
    store_open(&c, STORE->date);
    if (STORE->locked || STORE->erase_generation != writer_generation || kz_erase(&writer)) STORE->notice = KZ_NOT_ERASED;
    else {
        STORE->answered--;                 // the last number goes into the settings
        STORE->scan = 0;
        STORE->generation++;               // invalidate a source already loaded from this card
    }
    STORE->last = writer.last;
    STORE->storing = 0;
    STORE->erased = asked;
    barrier();
    return true;
}

// On core 1, before anything else.
static void store_recall(void)
{
    struct kz_settings s = STORE->settings;
    struct clock c = start_clock(SHOTS->per_ms);
    develop_flush();
    store_open(&c, STORE->date);
    bool found = kz_recall(&writer, &s);
    if (found) STORE->settings = s;
    if (found && s.last > STORE->last) STORE->last = s.last;
    STORE->recalled = found ? RECALL_DONE : RECALL_NOTHING;
    develop_flush();
}

// One sector between the preview and mosaic. DNG pairs keep the repaired
// samples. The software fallback queues the untouched sensor data. Version 1 uses the X-E2 little-endian ABI. Keep the selected
// recipe too, so a changed look table cannot silently change an old photograph.
enum { QUEUE_AT = KZ_DNG_RAW - KZ_SECTOR, QUEUE_BYTES = KZ_DNG_BYTES - QUEUE_AT };
struct queue_header {
    uint32_t magic, version, folder, number, seed, files;
    uint8_t date[6];
    struct kz_dng photo;
    struct look recipe;
    uint32_t check;
};
_Static_assert(sizeof(struct queue_header) <= KZ_SECTOR && QUEUE_BYTES % KZ_SECTOR == 0, "queue layout");
static struct kz_pending pending;                 // only one source is developed at a time
static uint32_t pending_generation;

static uint32_t queue_check(const struct queue_header *h)
{
    uint32_t sum = 0;
    const uint8_t *p = (const uint8_t *)h;
    for (unsigned i = 0; i < __builtin_offsetof(struct queue_header, check); i++) sum = sum * 257 + p[i];
    return sum;
}

static bool queue_valid(const struct queue_header *h)
{
    const struct kz_dng *p = &h->photo;
    if (h->magic != 0x31515a4b || h->version != 1 || h->folder != pending.folder || h->number != pending.number ||
        (h->files != 0 && h->files != 2) || h->check != queue_check(h) || p->look >= sizeof looks / sizeof *looks ||
        p->stops >= LOOK_RANGES || p->frame >= KZ_FRAMES || !p->time[1] || !p->iso || p->lens.name[32] ||
        !looks[p->look].halation) return false;
    for (unsigned i = 0; i < sizeof h->recipe; i++)
        if (((const uint8_t *)&h->recipe)[i] != ((const uint8_t *)&looks[p->look])[i]) return false;
    return true;
}

// APP15 follows Exif. The 32-byte segment preserves the encoder's alignment.
// The directory prefix indexes pending files. Validate the tag as well before
// treating anything on a removable card as our own source.
struct effect_tag {
    uint8_t marker[8], version, frame, look, strength;
    uint16_t iso;
    uint8_t date[6];
    uint32_t seed, recipe, check;
};
_Static_assert(sizeof(struct effect_tag) == 32, "APP15 size");
_Static_assert(KZ_DNG_HEADER + 3 * KZ_PREVIEW_W * KZ_PREVIEW_H <= QUEUE_AT, "DNG padding");
static uint32_t effect_sum(const void *data, unsigned bytes, uint32_t sum)
{
    const uint8_t *p = data;
    while (bytes--) sum = sum * 257 + *p++;
    return sum;
}
static const uint8_t effect_marker[8] = { 255, 239, 0, 30, 'K', 'Z', 'F', 'X' };

static bool paused_jpeg(void)
{
    for (unsigned i = 0; i < SHOT_MOST; i++)
        if (SHOTS->each[i].state == SHOT_TAKEN && SHOTS->each[i].queued == JPEG_QUEUE &&
            SHOTS->each[i].order == developer.picture) return true;
    return false;
}

// A paused JPEG owns its decoded pixels in its own slot. The shared ISP
// output is free for new captures. A paused RAW can rebuild it from the DNG.
static uint32_t stage_picture(unsigned slot, volatile struct shot *s, uint32_t n)
{
    uint32_t raw = shot_raw(slot), file = shot_jpeg(slot);
    struct kz_dng photo = s->photo;
    uint32_t paused = paused_jpeg() ? developer.picture : 0;
    if (!paused) developer.next_row = 0;
    if (!s->repaired) {
        develop_flush();
        develop_repair(raw, &photo);
        s->repaired = 1;
    }
    bool ok = develop_picture(raw, &photo, file);
    developer.picture = paused;
    if (!ok) return 0;
    char date[19];
    kz_date_text(date, writer.date);
    if (s->files == 2) {
        kz_dng_header((uint8_t *)raw, &photo);
        kz_dng_date((uint8_t *)raw, date);
        for (uint32_t i = KZ_DNG_HEADER + 3 * KZ_PREVIEW_W * KZ_PREVIEW_H; i < KZ_DNG_RAW; i += 4)
            *(uint32_t *)(raw + i) = 0;
        develop_flush();
        return KZ_DNG_BYTES;
    }
    struct sample_lines *lines = (struct sample_lines *)SHOT_LINES;
    uint8_t *to = kz_photo_exif((uint8_t *)file, (uint8_t *)(file + JPEG_STEP), &photo,
                                (const uint8_t *)(raw + KZ_DNG_HEADER), &developer.encoder, lines->luma[0]);
    if (!to) return 0;
    kz_photo_date((uint8_t *)file, date);
    const struct look *recipe = &looks[photo.look];
    struct effect_tag tag = { .version = 1, .frame = photo.frame, .look = photo.look, .strength = recipe->halation,
        .iso = photo.iso, .seed = s->seed, .recipe = effect_sum(recipe, sizeof *recipe, 0) };
    for (unsigned i = 0; i < 8; i++) tag.marker[i] = effect_marker[i];
    for (unsigned i = 0; i < 6; i++) tag.date[i] = writer.date[i];
    tag.check = effect_sum(&tag, sizeof tag - 4, writer.folder * 10000 + n);
    for (unsigned i = 0; i < sizeof tag; i++) *to++ = ((const uint8_t *)&tag)[i];
    struct kz_frame f = kz_frame(photo.frame);
    uint32_t from = PROCESSOR_PICTURE + (KZ_PHOTO_H - f.h) * PROCESSOR_PITCH + KZ_PHOTO_W - f.w;
    uint32_t bytes = encode_picture(f, from, PROCESSOR_PITCH, file, (uint32_t)to, 0, false);
    for (unsigned i = bytes; i & 511; i++) *(volatile uint8_t *)PAST_CACHE(file + i) = 0;
    return bytes;
}

static bool load_jpeg(unsigned slot, volatile struct shot *s)
{
    uint32_t raw = shot_raw(slot), file = shot_jpeg(slot), bytes = pending.bytes;
    const uint8_t *p = (const uint8_t *)file;
    if (bytes < 64 || p[0] != 255 || p[1] != 216 || p[2] != 255 || p[3] != 225 ||
        p[bytes - 2] != 255 || p[bytes - 1] != 217) return false;
    unsigned at = 4 + 256 * p[4] + p[5];
    struct effect_tag tag;
    if (at < 4098 || at % 16 != 2 || at + sizeof tag >= bytes) return false;
    for (unsigned i = 0; i < sizeof tag; i++) ((uint8_t *)&tag)[i] = p[at + i];
    for (unsigned i = 0; i < 8; i++) if (tag.marker[i] != effect_marker[i]) return false;
    if (tag.version != 1 || !tag.iso || tag.frame >= KZ_FRAMES || tag.look >= sizeof looks / sizeof *looks ||
        !tag.strength || tag.strength != looks[tag.look].halation ||
        tag.recipe != effect_sum(&looks[tag.look], sizeof *looks, 0) ||
        tag.check != effect_sum(&tag, sizeof tag - 4, pending.folder * 10000 + pending.number)) return false;
    struct kz_frame f = kz_frame(tag.frame);
    struct kz_stream stream = { .memory = p, .pos = KZ_SECTOR, .remaining = bytes };
    struct kz_jpeg *j = (struct kz_jpeg *)raw;
    if (!kz_jpeg_open(j, &stream) || j->width != f.w || j->height != f.h ||
        j->parts != 3 || j->across != 2 || j->down != 1 || !develop_may(developer.failed)) return false;
    develop_flush();
    if (!processor_decode(file, bytes, raw + KZ_DNG_RAW, f.w * f.h * 2u, SHOTS->per_ms)) return false;
    TRACE(39)++;
    s->photo = (struct kz_dng){ .frame = tag.frame, .iso = tag.iso, .look = tag.look };
    s->marker = at;
    s->seed = tag.seed;
    s->queued = JPEG_QUEUE;
    s->repaired = 1;
    s->preview = KZ_PREVIEW_H;
    for (unsigned i = 0; i < 6; i++) s->date[i] = tag.date[i];
    return true;
}

static bool store_stage(void)
{
    int slot = shot_oldest(SHOT_STAGE);
    if (slot < 0 || STORE->leave) return false;
    volatile struct shot *s = &SHOTS->each[slot];
    struct clock c = start_clock(SHOTS->per_ms);
    STORE->storing = 1;
    store_open(&c, s->date);
    uint32_t n;
    bool native = develop_may(developer.failed);
    enum kz_written result = STORE->locked ? KZ_CARD_LOST :
        kz_stage_begin(&writer, &n, JPEG_STEP + (!native && s->files == 2 ? KZ_DNG_BYTES : 0));
    uint32_t bytes = QUEUE_BYTES;
    if (!result && native) {
        STORE->storing = 0;
        barrier();  // Review can claim the codecs while we are only writing the card.
        if (SHOTS->stop) return true;
        bytes = stage_picture((unsigned)slot, s, n);
        STORE->storing = 1;
        if (!bytes) result = KZ_CARD_LOST;
    }
    if (!result && (!native || s->files == 2)) {
        uint32_t at = shot_raw(slot) + QUEUE_AT;
        develop_flush();
        struct queue_header *h = (struct queue_header *)PAST_CACHE(at);
        for (unsigned i = 0; i < KZ_SECTOR; i++) ((uint8_t *)h)[i] = 0;
        h->magic = 0x31515a4b;
        h->version = 1;
        h->folder = writer.folder;
        h->number = n;
        h->seed = s->seed;
        h->files = s->files;
        for (unsigned i = 0; i < 6; i++) h->date[i] = s->date[i];
        h->photo = s->photo;
        h->recipe = looks[h->photo.look];
        h->check = queue_check(h);
        barrier();
        if (!native) result = kz_write_file(&writer, n, "KZQ", (const uint8_t *)at, QUEUE_BYTES);
    }
    if (!result && native) {
        barrier();
        result = kz_stage_file(&writer, n, s->files == 2,
                               (const uint8_t *)(s->files == 2 ? shot_raw(slot) : shot_jpeg(slot)), bytes);
        if (!result && s->files == 2) TRACE(20)++;
    }
    if (!result) {
        if (n < STORE->last) STORE->answered--;
        STORE->last = n;
        STORE->scan = 1;
        TRACE(37)++;
        barrier();
        s->state = SHOT_NONE;
    } else if (!STORE->leave) {
        // The card may still have room for just a JPEG. Keep the RAM source
        // and try the normal path, with its usual error reporting.
        s->state = SHOT_TAKEN;
    }
    STORE->storing = 0;
    return true;
}

static bool store_load(void)
{
    int slot = shot_oldest(SHOT_LOADING);
    if (slot < 0 || STORE->leave) return false;
    volatile struct shot *s = &SHOTS->each[slot];
    struct clock c = start_clock(SHOTS->per_ms);
    STORE->storing = 1;
    store_open(&c, STORE->date);
    pending_generation = writer_generation;
    uint32_t raw = shot_raw(slot), at = raw + QUEUE_AT;
    develop_flush();
    bool ok = kz_pending_find(&writer, &pending);
    if (ok && pending.number) {
        bool jpeg = pending.source == KZ_MARKED_JPEG, dng = pending.source == KZ_MARKED_DNG;
        uint32_t capacity = jpeg ? JPEG_STEP : dng ? KZ_DNG_BYTES : QUEUE_BYTES;
        ok = (jpeg || pending.bytes == capacity) && kz_pending_load(&writer, &pending,
             (uint8_t *)(jpeg ? shot_jpeg(slot) : dng ? raw : at), capacity);
    }
    develop_flush();
    const struct queue_header *h = (const struct queue_header *)PAST_CACHE(at);
    STORE->storing = 0;
    if (ok && pending.number && pending.source == KZ_MARKED_JPEG) {
        barrier();
        if (SHOTS->stop) return true;    // leave SHOT_LOADING for the next service
        ok = load_jpeg((unsigned)slot, s);
    } else if (ok && pending.number && (ok = queue_valid(h))) {
        s->photo = h->photo;
        s->files = h->files;
        s->seed = h->seed;
        s->queued = pending.source == KZ_MARKED_DNG ? DNG_QUEUE : MOSAIC_QUEUE;
        if (s->queued == DNG_QUEUE) {
            ok = h->files == 2;
            s->repaired = 1;
            s->preview = KZ_PREVIEW_H;
        }
        for (unsigned i = 0; i < 6; i++) s->date[i] = h->date[i];
    }
    if (ok && pending.number && pending_generation == STORE->generation) {
        s->number = pending.number;
        TRACE(38)++;
        barrier();
        s->state = SHOT_TAKEN;
    } else {
        if (!STORE->leave && pending_generation == STORE->generation) {
            STORE->scan = 0;
            if (pending.number) STORE->notice = KZ_NOT_SAVED;
        }
        s->state = SHOT_NONE;
    }
    STORE->storing = 0;
    return true;
}

// The oldest still that is developed. False if there is none, or if it has to wait.
static bool store_next(void)
{
    int slot = shot_oldest(SHOT_FAILED);
    if (slot >= 0) {
        STORE->scan = 0;
        STORE->notice = KZ_NOT_SAVED;
        TRACE(21) = STILL_CARD;
        SHOTS->each[slot].state = SHOT_STORED;
        return true;
    }
    slot = shot_oldest(SHOT_READY);
    if (slot < 0 || STORE->leave) return false;
    volatile struct shot *s = &SHOTS->each[slot];
    uint32_t raw = shot_raw((unsigned)slot), jpeg = shot_jpeg((unsigned)slot), files = s->files, bytes = s->bytes, n = 0;
    struct clock c = start_clock(SHOTS->per_ms);
    char date[19];
    STORE->storing = 1;
    store_open(&c, s->date);
    kz_date_text(date, writer.date);
    if (s->queued != JPEG_QUEUE) kz_dng_date((uint8_t *)PAST_CACHE(raw), date);
    if (files != 1) {
        kz_photo_date((uint8_t *)PAST_CACHE(jpeg), date);
        for (uint32_t i = bytes; i & (KZ_SECTOR - 1) && i < JPEG_STEP; i++) *(volatile uint8_t *)PAST_CACHE(jpeg + i) = 0;
    }
    barrier();
    enum kz_written result = KZ_CARD_LOST;
    if (!STORE->locked && s->queued) {
        uint32_t stored;
        if (pending_generation == writer_generation && kz_pending_open(&writer, &pending, &stored)) {
            n = pending.number;
            s->stored = stored;
            result = KZ_WRITTEN;
        }
    } else if (!STORE->locked) result = kz_write_begin(&writer, &n);
    if (!result) {
        if (s->stored) n = s->number;       // the other file of a pair
        s->number = n;
    }
    for (unsigned kind = 0; !result && kind < 2; kind++) {
        if (files == !kind || (kind && s->queued == DNG_QUEUE)) continue;     // 0 is the JPEG alone, 1 the DNG alone
        uint32_t at = kind ? raw : jpeg, size = kind ? KZ_DNG_BYTES : bytes;
        if (s->stored & 1u << kind) {
            if (s->queued && !kz_pending_matches(&writer, n, kind, (const uint8_t *)PAST_CACHE(at), size)) result = KZ_CARD_LOST;
            continue;
        }
        result = kz_write_file(&writer, n, kind ? "DNG" : "JPG", (const uint8_t *)at, size);
        if (result) break;
        // A saved high number must not roll us into a new folder on every restart.
        if (!s->queued) {
            if (n < STORE->last) STORE->answered--;
            STORE->last = n;
        }
        s->stored |= 1u << kind;
        TRACE(20)++;
    }
    if (s->queued && !result && !kz_pending_finish(&writer, &pending, files == 2 && s->queued != DNG_QUEUE ? 3 : 1)) result = KZ_CARD_LOST;
    if (result && STORE->leave) {           // later, from its beginning
        STORE->storing = 0;
        return false;
    }
    if (result) {
        if (s->queued && pending_generation == writer_generation) STORE->scan = 0;
        TRACE(21) = STILL_CARD;
        STORE->notice = s->stored ? KZ_RAW_NOT_SAVED : KZ_NOT_SAVED;        // the JPEG goes first
    }
    s->state = SHOT_STORED;
    STORE->storing = 0;
    barrier();
    return true;
}

// On core 1, with its interrupts off.
static void develop_work(void)
{
    develop_flush();
    // Fuji can reuse the packed frame while it has control. Start that
    // JPEG again from the retained mosaic. Review uses its own buffer.
    if (SHOTS->restart) {
        if (!paused_jpeg()) {
            developer.picture = developer.next_row = 0;
            TRACE(35) = 0;
        }
        SHOTS->restart = 0;
    }
    SHOTS->parked = 0;
    while (!SHOTS->stop) {
        if (store_stage()) continue;
        if (shot_count() >= 2 && store_next()) continue;
        if (!SHOTS->parked && develop_next()) continue;
        if (!store_erase() && !store_settings() && !store_next() && !store_load()) break;
    }
    develop_flush();
}

static bool develop_busy(void) { return SECOND->work != 0; }
static bool store_waits(void) { return shot_count() || STORE->asked != STORE->answered || STORE->erase != STORE->erased; }

static void develop_begin(uint32_t per_ms, void (*work)(void))
{
    SHOTS->stop = STORE->leave = 0;
    SHOTS->per_ms = per_ms;
    SECOND->stack = (uint32_t)second_stack + sizeof second_stack;
    barrier();
    SECOND->work = (uint32_t)work;
    barrier();
#ifdef KZ_XE2_COLD
    REG(0xfffb40cc) = 1 << 24;              // it sleeps until line 120
#endif
}

static void develop_service(uint32_t per_ms, bool shooting, bool idle)
{
    SHOTS->shooting = shooting;
    if (develop_busy()) return;
    if (!store_waits()) {
        if (shooting || !idle || !STORE->scan || STORE->locked || !STORE->sectors) return;
        int slot = shot_free();
        if (slot < 0) return;
        SHOTS->each[slot] = (struct shot){ .order = ++SHOTS->serial, .state = SHOT_LOADING };
    }
    // Let the second core sleep until capture ends or a card write needs it.
    if (shooting && SHOTS->parked && STORE->asked == STORE->answered &&
        STORE->erase == STORE->erased && shot_oldest(SHOT_READY) < 0 && shot_oldest(SHOT_STAGE) < 0 && shot_oldest(SHOT_LOADING) < 0) return;
    develop_begin(per_ms, develop_work);
}

// With both cores Kaizen's, once: what it remembers from last time.
static void settings_recall(uint32_t per_ms)
{
    struct clock c = start_clock(per_ms);
    if (STORE->recalled != RECALL_NOT_YET || develop_busy()) return;
    develop_begin(per_ms, store_recall);
    while (develop_busy() && tick(&c) < 3000) {}
}

static struct kz_settings settings_now(const struct ui *u)
{
    struct kz_settings s = { .setup = u->views.kept };
    for (unsigned i = 0; i < KZ_ROWS; i++) s.choice[i] = u->menu.committed[i];
    return s;
}

// At the start. Without a file they are Fuji's, and the first change makes one.
static void settings_use(struct ui *u)
{
    if (STORE->recalled == RECALL_DONE) {
        struct kz_settings s = STORE->settings;
        for (unsigned i = 0; i < KZ_ROWS; i++) u->menu.committed[i] = u->menu.selected[i] = s.choice[i];
        u->views.kept = u->views.trial = s.setup;
    }
    STORE->settings = settings_now(u);
    STORE->recalled = RECALL_DONE;
}

// The factory has a value for each of Fuji's eleven levels. Kaizen has the five in the middle.
#define BACKLIGHT REG(0xfff86008)
static uint32_t backlight(const struct ui *u)
{
    const uint8_t *factory = factory_data();
    return factory ? factory[0xe22 + 5 + u->views.trial.brightness] * 4u : 0;
}

static void settings_follow(const struct ui *u)
{
    static uint32_t shown;                  /* the register is only for writing */
    uint32_t light = backlight(u);
    if (light && shown != light) BACKLIGHT = shown = light;
    struct kz_settings now = settings_now(u), before = STORE->settings;
    if (kz_same_settings(&now, &before) || STORE->asked != STORE->answered) return;
    STORE->settings = now;
    barrier();
    STORE->asked++;
    barrier();
}

// Core 1 leaves Fuji's image hardware alone, until develop_service. It may go on storing.
static bool develop_rests(uint32_t per_ms)
{
    struct clock c = start_clock(per_ms);
    SHOTS->stop = 1;
    barrier();
    while (develop_busy() && !STORE->storing)
        if (tick(&c) > 1000) return false;
    return true;
}

// Before core 1 goes back to Fuji. The work goes on later where it stopped.
static bool develop_pause(uint32_t per_ms)
{
    struct clock c = start_clock(per_ms);
    SHOTS->stop = STORE->leave = 1;
    barrier();
    while (develop_busy())
        if (tick(&c) > 4000) return false;
    SHOTS->restart = 1;
    return true;
}

// With Fuji running, right before Kaizen takes over.
static void store_meet(void)
{
    void (*calendar)(uint8_t *) = (void (*)(uint8_t *))0x951f98;
    uint8_t date[16] = { 0 };
    uint32_t volume = FUJI_VOLUME;
    calendar(date);
    for (unsigned i = 0; i < 6; i++) STORE->date[i] = date[i];
    STORE->address = FUJI_CARD_ADDRESS;
    STORE->sectors = FUJI_CARD_SECTORS;
    STORE->scan = 1;
    STORE->locked = !volume || REG(volume + VOLUME_TROUBLE) & 0x17;
    STORE->last = volume ? *(volatile uint16_t *)(volume + VOLUME_LAST) : 0;
    STORE->wanted = STORE->used = 0;
    barrier();
}

static volatile bool store_done;
static void store_mounted(uint32_t nothing) { (void)nothing; store_done = true; }
static void store_unmounted(uint32_t nothing)
{
    (void)nothing;
    ((void (*)(void (*)(uint32_t)))0x12001b8)(store_mounted);
}

// Fuji keeps parts of the file system in RAM. After Kaizen has written to the card, Fuji has to
// start over with it, as after it was a disk for a computer. With Fuji running, and in its UI task:
// if that one asks for the card meanwhile, it shows a card error and takes no photo.
static void store_return(void)
{
    if (!STORE->changed) return;
    STORE->changed = 0;
    store_done = false;
    ((void (*)(void (*)(uint32_t)))0x9a7860)(store_unmounted);
    for (unsigned i = 0; i < 300 && !store_done; i++) fuji_delay(1);
}
