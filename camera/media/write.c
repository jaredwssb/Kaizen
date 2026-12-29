#include "write.h"
#include "exfat.h"

enum { ENTRY = 32, DIRECTORY = 0x10, LABEL = 0x08, ARCHIVE = 0x20, END = 0x0fffffff, NUMBERS = 9999 };

static uint32_t get(const uint8_t *p, unsigned bytes)
{
    uint32_t v = 0;
    while (bytes--) v = v << 8 | p[bytes];
    return v;
}
static void store_le(uint8_t *p, unsigned bytes, uint32_t v)
{
    for (; bytes--; v >>= 8) *p++ = (uint8_t)v;
}
static bool ends(uint32_t link) { return link >= 0x0ffffff8u; }
static bool usable(const struct kz_writer *w, uint32_t cluster) { return cluster >= 2 && cluster <= w->volume.last; }
static uint32_t sector_of(const struct kz_writer *w, uint32_t cluster)
{
    return w->volume.data + (cluster - 2) * w->volume.per_cluster;
}

// The window onto the card. What has changed in it goes to every copy of the FAT.
static bool flush(struct kz_writer *w)
{
    const struct kz_volume *v = &w->volume;
    uint32_t first = w->window + w->dirty[0], count = w->dirty[1] - w->dirty[0];
    if (w->dirty[1] <= w->dirty[0]) return true;
    bool fat = first >= v->fat && first < v->fat + v->fat_size;
    for (uint32_t copy = 0; copy < (fat ? v->copies : 1); copy++)
        if (!w->write(w->device, first + copy * v->fat_size, count, w->block + w->dirty[0] * KZ_SECTOR)) return false;
    w->dirty[0] = KZ_WINDOW;
    w->dirty[1] = 0;
    return true;
}
static void forget(struct kz_writer *w)
{
    w->filled = 0;
    w->dirty[0] = KZ_WINDOW;
    w->dirty[1] = 0;
}
// A sector in the window. The ones after it, up to `end`, are read along.
static uint8_t *look(struct kz_writer *w, uint32_t sector, uint32_t end)
{
    if (sector - w->window >= w->filled) {
        uint32_t count = end - sector < KZ_WINDOW ? end - sector : KZ_WINDOW;
        if (!flush(w)) return 0;
        forget(w);
        if (!w->read(w->device, sector, count, w->block)) {
            w->unread = true;
            return 0;
        }
        w->window = sector;
        w->filled = count;
    }
    return w->block + (sector - w->window) * KZ_SECTOR;
}
static void changed(struct kz_writer *w, uint32_t sector)
{
    uint32_t at = sector - w->window;
    if (at < w->dirty[0]) w->dirty[0] = at;
    if (at + 1 > w->dirty[1]) w->dirty[1] = at + 1;
}

static uint8_t *link_at(struct kz_writer *w, uint32_t cluster)
{
    const struct kz_volume *v = &w->volume;
    uint8_t *block = look(w, v->fat + cluster / 128, v->fat + v->last / 128 + 1);
    return block ? block + cluster % 128 * 4 : 0;
}
static bool set_link(struct kz_writer *w, uint32_t cluster, uint32_t to)
{
    uint8_t *link = link_at(w, cluster);
    if (!link) return false;
    // The upper four bits are not part of it on FAT32.
    store_le(link, 4, w->volume.ex ? (to == END ? 0xffffffffu : to) : (get(link, 4) & 0xf0000000u) | to);
    changed(w, w->volume.fat + cluster / 128);
    return true;
}

// The byte of exFAT's map with this cluster.
static uint32_t map_sector(const struct kz_writer *w, uint32_t cluster) { return w->map + (cluster - 2) / (8 * KZ_SECTOR); }
static uint8_t *map_at(struct kz_writer *w, uint32_t cluster)
{
    uint8_t *block = look(w, map_sector(w, cluster), map_sector(w, w->volume.last) + 1);
    return block ? block + (cluster - 2) / 8 % KZ_SECTOR : 0;
}

// Free clusters for so many, in the order of the card, as runs. Nothing is written yet.
static enum kz_written find_room(struct kz_writer *w, uint32_t wanted, unsigned *count)
{
    uint32_t at = usable(w, w->from) ? w->from : 2;
    unsigned n = 0;
    uint32_t spare = w->spare;
    for (uint32_t looked = 2; looked <= w->volume.last && (wanted || spare); looked++) {
        const uint8_t *link = w->volume.ex ? map_at(w, at) : link_at(w, at);
        if (!link) return KZ_CARD_LOST;
        if (w->volume.ex ? !(*link >> (at - 2) % 8 & 1) : !(get(link, 4) & 0x0fffffffu)) {
            if (!wanted) spare--;
            else if (n && w->runs[n - 1].first + w->runs[n - 1].count == at) w->runs[n - 1].count++;
            else if (n == KZ_RUNS) return KZ_CARD_FULL;
            else {
                w->runs[n].first = at;
                w->runs[n++].count = 1;
            }
            if (wanted) wanted--;
        }
        at = at == w->volume.last ? 2 : at + 1;
    }
    *count = n;
    return wanted || spare ? KZ_CARD_FULL : KZ_WRITTEN;
}
// Makes one chain of them.
static bool take_room(struct kz_writer *w, unsigned count)
{
    uint32_t used = 0;
    w->straight = w->volume.ex && count == 1;
    for (unsigned n = 0; n < count; n++) {
        uint32_t first = w->runs[n].first, last = first + w->runs[n].count - 1;
        used += w->runs[n].count;
        w->from = last + 1;
        if (w->straight) break;
        for (uint32_t c = first; c < last; c++)
            if (!set_link(w, c, c + 1)) return false;
        if (!set_link(w, last, n + 1 < count ? w->runs[n + 1].first : END)) return false;
    }
    for (unsigned n = 0; w->volume.ex && n < count; n++)
        for (uint32_t c = w->runs[n].first; c < w->runs[n].first + w->runs[n].count; c++) {
            uint8_t *map = map_at(w, c);
            if (!map) return false;
            *map |= (uint8_t)(1u << (c - 2) % 8);
            changed(w, map_sector(w, c));
        }
    if (!flush(w)) return false;
    // Computers trust these two numbers. Fuji leaves them unknown, and so they stay then.
    if (!w->volume.info) return true;
    uint8_t *info = look(w, w->volume.info, w->volume.info + 1);
    if (!info) return false;
    if (get(info, 4) != 0x41615252 || get(info + 484, 4) != 0x61417272) return true;
    uint32_t free = get(info + 488, 4);
    if (free == 0xffffffffu) return true;
    store_le(info + 488, 4, free > used ? free - used : 0xffffffffu);
    store_le(info + 492, 4, w->from - 1);
    changed(w, w->volume.info);
    return flush(w);
}

static void stamp(const struct kz_writer *w, uint8_t *entry, uint32_t cluster)
{
    const uint8_t *d = w->date;
    uint32_t day = (uint32_t)(d[0] + 20) << 9 | (uint32_t)d[1] << 5 | d[2];
    uint32_t time = (uint32_t)d[3] << 11 | (uint32_t)d[4] << 5 | d[5] / 2;
    store_le(entry + 12, 2, 0);
    store_le(entry + 14, 2, time);
    store_le(entry + 16, 2, day);
    store_le(entry + 18, 2, day);
    store_le(entry + 20, 2, cluster >> 16);
    store_le(entry + 22, 2, time);
    store_le(entry + 24, 2, day);
    store_le(entry + 26, 2, cluster & 0xffff);
}
static uint32_t first_of(const uint8_t *entry) { return get(entry + 20, 2) << 16 | get(entry + 26, 2); }

// Reads a folder. `each` sees every entry in use. Remembers where a new one can go, or the folder's last cluster.
struct walk {
    struct kz_pending job;
    unsigned pending;
    uint32_t sector, offset, tail;
    uint32_t end, room;             // exFAT: the sector where the folder ends, 0 if that is further on, and how many fit
};
typedef void (*see_entry)(const uint8_t *, uint32_t *);

static bool same(const uint8_t *, const char *, unsigned);
static uint32_t number(const uint8_t *, unsigned);
static void pending_entry(struct walk *to, const uint8_t *e, uint32_t sector, unsigned offset, bool straight)
{
    if (e[11] & DIRECTORY) return;
    enum kz_source source;
    if (same(e, "KZFX", 4) && same(e + 8, "JPG", 3)) source = KZ_MARKED_JPEG;
    else if (same(e, "KZFX", 4) && same(e + 8, "DNG", 3)) source = KZ_MARKED_DNG;
    else if (same(e, "DSCF", 4) && same(e + 8, "KZQ", 3)) source = KZ_MOSAIC;
    else return;
    uint32_t n = number(e + 4, 4);
    if (!n) return;
    to->pending++;
    if (!to->job.number || n < to->job.number)
        to->job = (struct kz_pending){ 0, n, sector, offset, first_of(e), get(e + 28, 4), straight, source };
}

// The entries of a file stay within a sector, which the card writes as a whole or not at all.
static bool walk_ex(struct kz_writer *w, const uint32_t *place, struct walk *to, see_entry each, uint32_t *found)
{
    struct kz_ex_set set;
    set.left = 0;
    uint32_t cluster = place[0], left = place[1] / KZ_SECTOR >> __builtin_ctz(w->volume.per_cluster), end = 0;
    for (unsigned clusters = 0; clusters < 4096; clusters++) {
        if (!usable(w, cluster)) return false;
        uint32_t first = sector_of(w, cluster);
        for (uint32_t s = first; s < first + w->volume.per_cluster; s++) {
            unsigned free = 0;
            const uint8_t *block = end ? 0 : look(w, s, first + w->volume.per_cluster);
            if (!end && !block) return false;
            for (unsigned i = 0; i < KZ_SECTOR; i += ENTRY) {
                if (!end && !block[i]) end = s;
                if (!end && block[i] & 0x80) {
                    free = 0;
                    if (kz_ex_take(&set, block + i)) {
                        each(set.entry, found);
                        if (i >= 64 && block[i - 64] == KZ_EX_FILE && block[i - 63] == 2 &&
                            block[i - 32] == KZ_EX_PLACE && block[i] == KZ_EX_NAME)
                            pending_entry(to, set.entry, s, i - 64, set.straight);
                    }
                    continue;
                }
                if (!end) set.left = 0;
                if ((free += ENTRY) < KZ_EX_SET) continue;
                free = 0;
                if (!to->room++) {
                    to->sector = s;
                    to->offset = i + ENTRY - KZ_EX_SET;
                    to->end = end;
                }
            }
            if (end && to->room >= 3 + 2 * to->pending) return true;
        }
        if (left) {
            if (!--left) return true;
            cluster++;
            continue;
        }
        const uint8_t *link = link_at(w, cluster);
        if (!link) return false;
        cluster = get(link, 4);
        if (ends(cluster)) return true;
    }
    return false;
}

static bool walk(struct kz_writer *w, const uint32_t *place, struct walk *to, see_entry each, uint32_t *found)
{
    uint32_t cluster = place[0];
    *to = (struct walk){ 0 };
    if (w->volume.ex) return walk_ex(w, place, to, each, found);
    for (unsigned clusters = 0; clusters < 4096; clusters++) {      // or it goes round in a circle
        if (!usable(w, cluster)) return false;
        uint32_t first = sector_of(w, cluster);
        for (uint32_t s = first; s < first + w->volume.per_cluster; s++) {
            const uint8_t *block = look(w, s, first + w->volume.per_cluster);
            if (!block) return false;
            for (unsigned i = 0; i < KZ_SECTOR; i += ENTRY) {
                if (!to->sector && (!block[i] || block[i] == 0xe5)) {
                    to->sector = s;
                    to->offset = i;
                }
                if (!block[i]) return true;
                if (block[i] != 0xe5 && !(block[i + 11] & LABEL)) {
                    each(block + i, found);
                    pending_entry(to, block + i, s, i, false);
                }
            }
        }
        to->tail = cluster;
        const uint8_t *link = link_at(w, cluster);
        if (!link) return false;
        cluster = get(link, 4) & 0x0fffffffu;
        if (ends(cluster)) return true;
    }
    return false;
}

// One cluster with nothing in it.
static enum kz_written new_cluster(struct kz_writer *w, uint32_t *cluster)
{
    unsigned count;
    enum kz_written result = find_room(w, 1, &count);
    if (result) return result;
    *cluster = w->runs[0].first;
    forget(w);
    for (uint32_t i = 0; i < sizeof w->block; i++) w->block[i] = 0;
    for (uint32_t i = 0; i < w->volume.per_cluster; i += KZ_WINDOW) {
        uint32_t left = w->volume.per_cluster - i;
        if (!w->write(w->device, sector_of(w, *cluster) + i, left < KZ_WINDOW ? left : KZ_WINDOW, w->block)) return KZ_CARD_LOST;
    }
    return KZ_WRITTEN;
}

// Writes the entry into the place that `walk` found, or makes the folder longer first.
static enum kz_written enter(struct kz_writer *w, struct walk *to, const uint8_t *entry)
{
    if (w->volume.ex) {
        uint8_t set[KZ_EX_SET], *block;
        if (!to->sector) return KZ_CARD_FULL;
        if (to->end && to->end != to->sector) {     // the folder goes on after this sector
            if (!(block = look(w, to->end, to->end + 1))) return KZ_CARD_LOST;
            for (unsigned i = 0; i < KZ_SECTOR; i += ENTRY)
                if (!block[i]) block[i] = KZ_EX_UNUSED;
            changed(w, to->end);
            if (!flush(w)) return KZ_CARD_LOST;
        }
        if (!(block = look(w, to->sector, to->sector + 1))) return KZ_CARD_LOST;
        kz_ex_make(set, entry, w->volume.per_cluster * KZ_SECTOR, w->straight);
        for (unsigned i = to->offset; to->end && i < KZ_SECTOR; i++) block[i] = 0;
        for (unsigned i = 0; i < KZ_EX_SET; i++) block[to->offset + i] = set[i];
        changed(w, to->sector);
        return flush(w) ? KZ_WRITTEN : KZ_CARD_LOST;
    }
    if (!to->sector) {
        uint32_t cluster;
        enum kz_written result = new_cluster(w, &cluster);
        if (result) return result;
        if (!take_room(w, 1) || !set_link(w, to->tail, cluster) || !flush(w)) return KZ_CARD_LOST;
        to->sector = sector_of(w, cluster);
        to->offset = 0;
    }
    uint8_t *block = look(w, to->sector, to->sector + 1);
    if (!block) return KZ_CARD_LOST;
    for (unsigned i = 0; i < ENTRY; i++) block[to->offset + i] = entry[i];
    changed(w, to->sector);
    return flush(w) ? KZ_WRITTEN : KZ_CARD_LOST;
}

static void entry_name(uint8_t *entry, const char *text)
{
    for (unsigned i = 0; i < ENTRY; i++) entry[i] = 0;
    for (unsigned i = 0; i < 11; i++) entry[i] = (uint8_t)*text++;
}

static enum kz_written new_folder(struct kz_writer *w, uint32_t parent, struct walk *to, const char *text, uint32_t *place)
{
    uint8_t entry[ENTRY];
    enum kz_written result = w->volume.ex && !to->sector ? KZ_CARD_FULL : new_cluster(w, place);
    if (result) return result;
    if (!w->volume.ex) {            // itself and the one above. The root counts as 0
        entry_name(w->block, ".          ");
        w->block[11] = DIRECTORY;
        stamp(w, w->block, place[0]);
        entry_name(w->block + ENTRY, "..         ");
        w->block[ENTRY + 11] = DIRECTORY;
        stamp(w, w->block + ENTRY, parent == w->volume.root ? 0 : parent);
        if (!w->write(w->device, sector_of(w, place[0]), 1, w->block)) return KZ_CARD_LOST;
    }
    if (!take_room(w, 1)) return KZ_CARD_LOST;
    place[1] = w->volume.ex ? w->volume.per_cluster * KZ_SECTOR : 0;
    entry_name(entry, text);
    entry[11] = DIRECTORY;
    stamp(w, entry, place[0]);
    return enter(w, to, entry);
}

static bool same(const uint8_t *a, const char *b, unsigned n)
{
    while (n--)
        if (*a++ != (uint8_t)*b++) return false;
    return true;
}
static uint32_t number(const uint8_t *p, unsigned n)
{
    uint32_t v = 0;
    for (; n--; p++) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + *p - '0';
    }
    return v;
}
static void see_photos(const uint8_t *entry, uint32_t *found)
{
    if (!same(entry, "DCIM       ", 11) || !(entry[11] & DIRECTORY)) return;
    found[0] = first_of(entry);
    found[1] = get(entry + 28, 4);
}
// The highest folder: its number, its place, and whether it is one of Fuji's.
static void see_folder(const uint8_t *entry, uint32_t *found)
{
    uint32_t n = number(entry, 3);
    if (!(entry[11] & DIRECTORY) || n < 100 || n < found[0]) return;
    found[0] = n;
    found[1] = first_of(entry);
    found[2] = get(entry + 28, 4);
    found[3] = same(entry + 3, "_FUJI   ", 8);
}
static void see_fuji(const uint8_t *entry, uint32_t *found)
{
    if (same(entry + 3, "_FUJI   ", 8)) see_folder(entry, found);
}
static void see_photo(const uint8_t *entry, uint32_t *found)
{
    uint32_t n = number(entry + 4, 4);
    if (!(entry[11] & DIRECTORY) && n > *found) *found = n;
}

static bool one_sector(void *writer, uint32_t sector, uint8_t *to)
{
    struct kz_writer *w = writer;
    bool ok = w->read(w->device, sector, 1, to);
    w->unread |= !ok;
    return ok;
}

// The file system, and where exFAT has its map, which has to be in one piece.
static bool mount(struct kz_writer *w)
{
    w->spare = 0;
    forget(w);
    if (!kz_mount(&w->volume, one_sector, w, w->sectors, w->block)) return false;
    if (!w->volume.ex) return true;
    uint32_t root = sector_of(w, w->volume.root), first = 0, bytes = 0;
    for (uint32_t i = 0; i < KZ_SECTOR && !bytes; i += ENTRY) {
        const uint8_t *entry = look(w, root, root + 1);
        if (!entry) return false;
        if (entry[i] != KZ_EX_BITMAP) continue;
        first = get(entry + i + 20, 4);
        bytes = get(entry + i + 24, 4);
    }
    if (!usable(w, first) || bytes < (w->volume.last + 6) / 8) return false;
    w->map = sector_of(w, first);
    for (uint32_t one = w->volume.per_cluster * KZ_SECTOR; bytes > one; bytes -= one, first++) {
        const uint8_t *link = link_at(w, first);
        if (!link || get(link, 4) != first + 1 || !usable(w, first + 1)) return false;
    }
    return true;
}

static enum kz_written begin(struct kz_writer *w, uint32_t *next, unsigned room)
{
    struct walk to;
    uint32_t photos[2] = { 0, 0 }, highest[4] = { 0, 0, 0, 0 }, last = 0;
    enum kz_written result;
    bool full = false, foreign_limit = false;
    if (!mount(w)) return KZ_CARD_LOST;
    if (!walk(w, (const uint32_t[2]){ w->volume.root, 0 }, &to, see_photos, photos)) return KZ_CARD_LOST;
    if (!photos[0] && (result = new_folder(w, w->volume.root, &to, "DCIM       ", photos))) return result;
    if (!walk(w, photos, &to, see_folder, highest)) return KZ_CARD_LOST;
    // A foreign folder at the DCF limit still leaves existing Fuji folders usable.
    if (highest[0] == 999 && !highest[3]) {
        foreign_limit = true;
        highest[0] = 0;
        if (!walk(w, photos, &to, see_fuji, highest)) return KZ_CARD_LOST;
        if (!highest[3]) return KZ_CARD_FULL;
    }
    if (highest[3]) {
        struct walk in;
        if (!walk(w, highest + 1, &in, see_photo, &last)) return KZ_CARD_LOST;
        if (w->last > last) last = w->last;
        full = w->volume.ex && in.room < room + 2 * in.pending;  // leave room for every pending pair
    }
    if (!highest[3] || last >= NUMBERS || full) {
        char text[] = "100_FUJI   ";
        uint32_t n = highest[0] ? highest[0] + 1 : 100, tens = n % 100;
        if (foreign_limit || n > 999) return KZ_CARD_FULL;
        if (last >= NUMBERS || w->last >= NUMBERS) last = 0;
        else if (!full) last = w->last;
        text[0] = (char)('0' + n / 100);
        text[1] = (char)('0' + tens / 10);
        text[2] = (char)('0' + tens % 10);
        if ((result = new_folder(w, photos[0], &to, text, highest + 1))) return result;
        highest[0] = n;
    }
    w->folder = highest[0];
    w->place[0] = highest[1];
    w->place[1] = highest[2];
    *next = last + 1;
    return KZ_WRITTEN;
}

enum kz_written kz_write_begin(struct kz_writer *w, uint32_t *next) { return begin(w, next, 2); }
enum kz_written kz_stage_begin(struct kz_writer *w, uint32_t *next, uint32_t output_bytes)
{
    enum kz_written result = begin(w, next, 3);
    // Allow for rounding of both files and for a directory extension on FAT32.
    if (!result) w->spare = (output_bytes >> __builtin_ctz(w->volume.per_cluster * KZ_SECTOR)) + 3;
    return result;
}

static enum kz_written write_named(struct kz_writer *w, uint32_t n, const char *extension, const uint8_t *data, uint32_t bytes, bool staged)
{
    uint8_t entry[ENTRY];
    struct walk to;
    uint32_t left = (bytes + KZ_SECTOR - 1) / KZ_SECTOR, size = w->volume.per_cluster, last = 0;
    uint32_t wanted = (left + size - 1) >> __builtin_ctz(size);
    unsigned count;
    enum kz_written result = wanted ? find_room(w, wanted, &count) : KZ_CARD_LOST;
    if (result) return result;
    for (unsigned i = 0; i < count; i++) {
        uint32_t sectors = w->runs[i].count * size;
        if (sectors > left) sectors = left;
        if (!w->write(w->device, sector_of(w, w->runs[i].first), sectors, data)) return KZ_CARD_LOST;
        data += sectors * KZ_SECTOR;
        left -= sectors;
    }
    uint32_t first = w->runs[0].first;
    w->last = n;
    if (!take_room(w, count) || !walk(w, w->place, &to, see_photo, &last)) return KZ_CARD_LOST;
    entry_name(entry, staged ? "KZFX0000   " : "DSCF0000   ");
    for (unsigned i = 7; i > 3; i--, n /= 10) entry[i] = (uint8_t)('0' + n % 10);
    for (unsigned i = 0; i < 3; i++) entry[8 + i] = (uint8_t)extension[i];
    entry[11] = ARCHIVE;
    stamp(w, entry, first);
    store_le(entry + 28, 4, bytes);
    return enter(w, &to, entry);
}

enum kz_written kz_write_file(struct kz_writer *w, uint32_t n, const char *extension, const uint8_t *data, uint32_t bytes)
{
    return write_named(w, n, extension, data, bytes, false);
}

enum kz_written kz_stage_file(struct kz_writer *w, uint32_t n, bool dng, const uint8_t *data, uint32_t bytes)
{
    return write_named(w, n, dng ? "DNG" : "JPG", data, bytes, true);
}

// Search Fuji folders in DCF order, including older folders after number rollover.
static void next_folder(const uint8_t *entry, uint32_t *found)
{
    uint32_t n = number(entry, 3);
    if (!(entry[11] & DIRECTORY) || !same(entry + 3, "_FUJI   ", 8) ||
        n <= found[0] || n >= found[1]) return;
    found[1] = n;
    found[2] = first_of(entry);
    found[3] = get(entry + 28, 4);
}

static void outputs(const uint8_t *entry, uint32_t *found)
{
    if (entry[11] & DIRECTORY || !same(entry, "DSCF", 4) || number(entry + 4, 4) != found[0]) return;
    unsigned kind = same(entry + 8, "JPG", 3) ? 0 : same(entry + 8, "DNG", 3) ? 1 : 2;
    if (kind == 2) return;
    found[1] |= 1u << kind;
    found[2 + 2 * kind] = first_of(entry);
    found[3 + 2 * kind] = get(entry + 28, 4);
}

// Validate the complete chain before reading or unlinking. Group adjacent clusters for DMA.
static unsigned queue_runs(struct kz_writer *w, const struct kz_pending *p)
{
    unsigned runs = 0;
    uint32_t size = w->volume.per_cluster * KZ_SECTOR, c = p->first;
    for (uint32_t left = p->bytes; left; ) {
        if (!usable(w, c)) return 0;
        if (runs && w->runs[runs - 1].first + w->runs[runs - 1].count == c) w->runs[runs - 1].count++;
        else {
            if (runs == KZ_RUNS) return 0;
            w->runs[runs].first = c;
            w->runs[runs++].count = 1;
        }
        left = left > size ? left - size : 0;
        if (p->straight) c++;
        else {
            const uint8_t *link = link_at(w, c);
            if (!link) return 0;
            c = get(link, 4) & (w->volume.ex ? 0xffffffffu : 0x0fffffffu);
            if (!left && !ends(c)) return 0;
        }
    }
    return runs;
}

bool kz_pending_find(struct kz_writer *w, struct kz_pending *p)
{
    struct walk in;
    uint32_t dcim[2] = { 0 }, folder[4] = { 99, 1000 };
    *p = (struct kz_pending){ 0 };
    if (!mount(w) || !walk(w, (uint32_t[2]){ w->volume.root, 0 }, &in, see_photos, dcim)) return false;
    if (!dcim[0]) return true;
    for (;;) {
        if (!walk(w, dcim, &in, next_folder, folder)) return false;
        if (folder[1] == 1000) return true;
        uint32_t last = 0;
        if (!walk(w, folder + 2, &in, see_photo, &last)) return false;
        if (in.job.number) break;
        folder[0] = folder[1];
        folder[1] = 1000;
    }
    *p = in.job;
    p->folder = folder[1];
    return true;
}

bool kz_pending_read(struct kz_writer *w, struct kz_pending *p, uint8_t *data, uint32_t bytes)
{
    return kz_pending_find(w, p) && (!p->number || (bytes == p->bytes && kz_pending_load(w, p, data, bytes)));
}

bool kz_pending_load(struct kz_writer *w, const struct kz_pending *p, uint8_t *data, uint32_t capacity)
{
    if (!p->bytes || p->bytes > capacity || capacity % KZ_SECTOR) return false;
    uint32_t bytes = ((p->bytes - 1) / KZ_SECTOR + 1) * KZ_SECTOR;
    unsigned runs = queue_runs(w, p);
    for (unsigned i = 0; i < runs; i++) {
        uint32_t n = w->runs[i].count * w->volume.per_cluster;
        if (n > bytes / KZ_SECTOR) n = bytes / KZ_SECTOR;
        if (!w->read(w->device, sector_of(w, w->runs[i].first), n, data)) return false;
        bytes -= n * KZ_SECTOR;
        data += n * KZ_SECTOR;
    }
    return !bytes;
}

// Reopen the original folder after other captures used the writer. Restarting after
// publication of one or both outputs must never make a second directory entry.
bool kz_pending_open(struct kz_writer *w, const struct kz_pending *p, uint32_t *stored)
{
    struct walk in;
    uint32_t dcim[2] = { 0 }, folder[4] = { p->folder - 1, p->folder + 1 }, files[6] = { p->number, 0 };
    if (!mount(w) || !walk(w, (uint32_t[2]){ w->volume.root, 0 }, &in, see_photos, dcim) || !dcim[0] ||
        !walk(w, dcim, &in, next_folder, folder) || folder[1] != p->folder ||
        !walk(w, folder + 2, &in, outputs, files) || in.job.number != p->number ||
        in.job.source != p->source || in.job.first != p->first || in.job.bytes != p->bytes || in.job.straight != p->straight ||
        in.job.sector != p->sector || in.job.offset != p->offset) return false;
    w->folder = p->folder;
    w->place[0] = folder[2];
    w->place[1] = folder[3];
    *stored = files[1];
    return true;
}

bool kz_pending_matches(struct kz_writer *w, uint32_t n, unsigned kind, const uint8_t *data, uint32_t bytes)
{
    struct walk in;
    uint32_t files[6] = { n, 0 };
    if (kind > 1 || bytes < KZ_SECTOR || !walk(w, w->place, &in, outputs, files)) return false;
    uint32_t first = files[2 + 2 * kind];
    if (!usable(w, first) || files[3 + 2 * kind] != bytes) return false;
    uint32_t at = sector_of(w, first);
    const uint8_t *header = look(w, at, at + 1);
    return header && same(header, (const char *)data, KZ_SECTOR);
}

bool kz_pending_finish(struct kz_writer *w, const struct kz_pending *p, uint32_t required)
{
    uint32_t stored;
    if (!kz_pending_open(w, p, &stored) || (stored & required) != required || !(required & 1)) return false;
    unsigned runs = queue_runs(w, p);
    if (!runs) return false;
    uint8_t *block = look(w, p->sector, p->sector + 1);
    if (!block) return false;
    if (p->source == KZ_MARKED_DNG) {
        // The staged DNG is the final RAW. Rename in one sector after JPEG publication.
        if (stored & 2) return false;
        uint8_t *entry = block + p->offset;
        if (w->volume.ex) {
            uint8_t *name = entry + 2 * ENTRY + 2;
            for (unsigned i = 0; i < 4; i++) name[2 * i] = (uint8_t)"DSCF"[i];
            uint16_t hash = 0, sum = 0;
            for (unsigned i = 0; i < 24; i++) hash = kz_ex_sum(hash, name[i]);
            store_le(entry + ENTRY + 4, 2, hash);
            for (unsigned i = 0; i < KZ_EX_SET; i++)
                if (i < 2 || i > 3) sum = kz_ex_sum(sum, entry[i]);
            store_le(entry + 2, 2, sum);
        } else for (unsigned i = 0; i < 4; i++) entry[i] = (uint8_t)"DSCF"[i];
        changed(w, p->sector);
        return flush(w);
    }
    // Remove the name first. Even a power loss while returning clusters cannot
    // leave a visible file pointing at space the next capture can reuse.
    if (w->volume.ex) {
        for (unsigned i = 0; i < KZ_EX_SET; i += ENTRY) block[p->offset + i] &= 0x7f;
    } else block[p->offset] = 0xe5;
    changed(w, p->sector);
    if (!flush(w)) return false;
    uint32_t freed = 0;
    for (unsigned i = 0; i < runs; i++)
        for (uint32_t j = 0; j < w->runs[i].count; j++) {
            uint32_t c = w->runs[i].first + j;
            if (w->volume.ex) {
                uint8_t *map = map_at(w, c);
                if (!map) return false;
                *map &= (uint8_t)~(1u << (c - 2) % 8);
                changed(w, map_sector(w, c));
            } else if (!set_link(w, c, 0)) return false;
            freed++;
        }
    if (!flush(w)) return false;
    if (w->volume.info) {
        uint8_t *info = look(w, w->volume.info, w->volume.info + 1);
        if (!info) return false;
        if (get(info, 4) == 0x41615252 && get(info + 484, 4) == 0x61417272 && get(info + 488, 4) != 0xffffffffu) {
            store_le(info + 488, 4, get(info + 488, 4) + freed);
            changed(w, w->volume.info);
        }
    }
    return flush(w);
}

static const char settings_name[] = "KAIZEN  SET";
static void see_settings(const uint8_t *entry, uint32_t *found)
{
    if (same(entry, settings_name, 11) && !(entry[11] & DIRECTORY) && get(entry + 28, 4) == KZ_RECORDS * KZ_RECORD) *found = first_of(entry);
}
// Their sector, 0 if there is no such file, and where in the root its name can go.
static enum kz_written find_settings(struct kz_writer *w, struct walk *to, uint32_t *sector)
{
    uint32_t cluster = 0;
    *sector = 0;
    if (!mount(w) || w->volume.per_cluster < KZ_RECORDS ||
        !walk(w, (const uint32_t[2]){ w->volume.root, 0 }, to, see_settings, &cluster) || (cluster && !usable(w, cluster))) return KZ_CARD_LOST;
    if (cluster) *sector = sector_of(w, cluster);
    return KZ_WRITTEN;
}

bool kz_recall(struct kz_writer *w, struct kz_settings *s)
{
    struct walk to;
    uint32_t sector;
    if (find_settings(w, &to, &sector) || !sector) return false;
    const uint8_t *records = look(w, sector, sector + KZ_RECORDS);
    return records && sector + KZ_RECORDS <= w->window + w->filled && kz_settings_read(records, s);
}

enum kz_written kz_keep(struct kz_writer *w, const struct kz_settings *s)
{
    struct walk to;
    uint8_t entry[ENTRY];
    uint32_t sector, cluster;
    enum kz_written result = find_settings(w, &to, &sector);
    if (result) return result;
    if (sector) {
        struct kz_settings before;
        forget(w);
        uint8_t *records = look(w, sector, sector + KZ_RECORDS);
        if (!records) return KZ_CARD_LOST;
        uint32_t count = kz_settings_read(records, &before) + 1;
        kz_settings_write(records + count % KZ_RECORDS * KZ_RECORD, s, count);
        changed(w, sector + count % KZ_RECORDS);
        return flush(w) ? KZ_WRITTEN : KZ_CARD_LOST;
    }
    if ((result = new_cluster(w, &cluster))) return result;
    kz_settings_write(w->block, s, 1);
    if (!w->write(w->device, sector_of(w, cluster) + 1, 1, w->block) || !take_room(w, 1)) return KZ_CARD_LOST;
    entry_name(entry, settings_name);
    entry[11] = ARCHIVE;
    stamp(w, entry, cluster);
    store_le(entry + 28, 4, KZ_RECORDS * KZ_RECORD);
    return enter(w, &to, entry);
}

// What stays when the card is erased: entries of the root, and the clusters of each as `runs`.
struct stays {
    uint8_t entries[KZ_SECTOR];
    unsigned bytes, runs, seen /* bits: after an erase that was cut off, a file can be there twice */;
    uint32_t clusters;
};
static bool stay_entry(struct stays *s, const uint8_t *entry, unsigned bytes)
{
    if (bytes > KZ_SECTOR - s->bytes) return false;
    while (bytes--) s->entries[s->bytes++] = *entry++;
    return true;
}
static bool stay_file(struct kz_writer *w, struct stays *s, uint32_t cluster, uint32_t bytes, bool straight)
{
    uint32_t one = w->volume.per_cluster * KZ_SECTOR;
    for (;; bytes -= one) {
        if (!bytes) return true;
        if (!usable(w, cluster)) return false;
        if (w->runs[s->runs - 1].first + w->runs[s->runs - 1].count == cluster) w->runs[s->runs - 1].count++;
        else if (s->runs == KZ_RUNS - 2) return false;
        else {
            w->runs[s->runs].first = cluster;
            w->runs[s->runs++].count = 1;
        }
        s->clusters++;
        if (bytes <= one) return true;
        const uint8_t *link = straight ? 0 : link_at(w, cluster);
        if (!straight && !link) return false;
        cluster = straight ? cluster + 1 : get(link, 4) & (w->volume.ex ? 0xffffffffu : 0x0fffffffu);
    }
}
static bool stays(struct stays *s, const uint8_t *entry)
{
    unsigned bit = entry[11] & (DIRECTORY | LABEL) ? 0 : same(entry, "FM_EXR2 BIN", 11) ? 1 : same(entry, settings_name, 11) ? 2 : 0;
    bool first = bit & ~s->seen;
    s->seen |= bit;
    return first;
}
static bool find_stays(struct kz_writer *w, struct stays *s)
{
    enum { UPPER = 0x82, NAME = 0x83, LONG = 0x0f };
    struct kz_ex_set set;
    uint8_t entry[ENTRY], whole[KZ_EX_SET];
    uint32_t cluster = w->volume.root;
    unsigned length = 0;
    set.left = 0;
    s->bytes = s->seen = 0;
    s->runs = s->clusters = 1;
    w->runs[0].first = cluster;
    w->runs[0].count = 1;                               // the root gets as short as it can be
    for (unsigned clusters = 0; clusters < 4096; clusters++) {
        if (!usable(w, cluster)) return false;
        uint32_t first = sector_of(w, cluster);
        for (uint32_t at = 0; at < w->volume.per_cluster * KZ_SECTOR; at += ENTRY) {
            const uint8_t *block = look(w, first + at / KZ_SECTOR, first + w->volume.per_cluster);
            if (!block) return false;
            for (unsigned i = 0; i < ENTRY; i++) entry[i] = block[at % KZ_SECTOR + i];
            if (!entry[0]) return true;
            if (!w->volume.ex) {
                if (entry[0] == 0xe5 || (entry[11] & 0x3f) == LONG) continue;
                bool file = stays(s, entry);
                if (!file && !(entry[11] & LABEL)) continue;
                if (!stay_entry(s, entry, ENTRY) ||
                    (file && !stay_file(w, s, first_of(entry), get(entry + 28, 4), false))) return false;
                continue;
            }
            if (entry[0] == KZ_EX_FILE) length = 0;
            for (unsigned i = 0; i < ENTRY && length < KZ_EX_SET; i++) whole[length++] = entry[i];
            if (entry[0] == KZ_EX_BITMAP || entry[0] == UPPER || entry[0] == NAME) {
                if (!stay_entry(s, entry, ENTRY) ||
                    (entry[0] != NAME && !stay_file(w, s, get(entry + 20, 4), get(entry + 24, 4), false))) return false;
            }
            if (kz_ex_take(&set, entry) && whole[1] == KZ_EX_ENTRIES - 1 && stays(s, set.entry) &&
                (!stay_entry(s, whole, KZ_EX_SET) ||
                 !stay_file(w, s, first_of(set.entry), get(set.entry + 28, 4), set.straight))) return false;
        }
        const uint8_t *link = link_at(w, cluster);
        if (!link) return false;
        cluster = get(link, 4) & (w->volume.ex ? 0xffffffffu : 0x0fffffffu);
        if (ends(cluster)) return true;
    }
    return false;
}
// The root's first sector, with `rest` at the start of the entries after them.
static bool write_stays(struct kz_writer *w, const struct stays *s, uint8_t rest)
{
    uint32_t sector = sector_of(w, w->volume.root);
    uint8_t *block = look(w, sector, sector + 1);
    if (!block) return false;
    for (unsigned i = 0; i < KZ_SECTOR; i++) block[i] = i < s->bytes ? s->entries[i] : i % ENTRY ? 0 : rest;
    changed(w, sector);
    return flush(w);
}
// The rest of its first cluster, from the end on: nothing old may follow where the folder ends, not even for a moment.
static bool clear_others(struct kz_writer *w)
{
    uint32_t first = sector_of(w, w->volume.root), size = w->volume.per_cluster;
    for (uint32_t s = size - 1; s; s--) {
        uint32_t start = s / KZ_WINDOW * KZ_WINDOW;
        uint8_t *block = look(w, first + start, first + size), any = 0;
        if (!block) return false;
        block += (s - start) * KZ_SECTOR;
        for (unsigned i = 0; i < KZ_SECTOR; i++) {
            any |= block[i];
            block[i] = 0;
        }
        if (any) changed(w, first + s);
        if (!flush(w)) return false;
    }
    return true;
}
// Frees all clusters but the `count` runs, in the FAT or in exFAT's map.
static bool free_others(struct kz_writer *w, unsigned count)
{
    const bool ex = w->volume.ex;
    const uint32_t each = ex ? 8 * KZ_SECTOR : 128, begin = ex ? 2 : 0, last = w->volume.last;
    // The first two links and what comes after the last cluster stay as well.
    w->runs[count].first = last + 1;
    w->runs[count++].count = each;
    w->runs[count].first = 0;
    w->runs[count++].count = 2;
    for (uint32_t c = begin; c <= last; c += each) {
        uint32_t sector = ex ? map_sector(w, c) : w->volume.fat + c / 128;
        uint8_t left[KZ_SECTOR] = { 0 }, *block = look(w, sector, (ex ? map_sector(w, last) : w->volume.fat + last / 128) + 1);
        if (!block) return false;
        for (unsigned n = 0; n < count; n++) {
            uint32_t from = w->runs[n].first, to = from + w->runs[n].count;
            if (from < c) from = c;
            if (to > c + each) to = c + each;
            for (; from < to; from++) {
                uint32_t i = from - c;
                if (ex) left[i / 8] |= (uint8_t)(block[i / 8] & 1u << i % 8);
                else store_le(left + 4 * i, 4, get(block + 4 * i, 4));
            }
        }
        bool differs = !ex;                             // the other copy of the FAT may
        for (unsigned i = 0; i < KZ_SECTOR; i++) {
            differs |= block[i] != left[i];
            block[i] = left[i];
        }
        if (differs) changed(w, sector);
    }
    return flush(w);
}

// Nothing in so many sectors, and in the window.
static bool clear(struct kz_writer *w, uint32_t sector, uint32_t count)
{
    forget(w);
    for (uint32_t i = 0; i < sizeof w->block; i++) w->block[i] = 0;
    for (uint32_t some; count; sector += some, count -= some) {
        some = count < KZ_WINDOW ? count : KZ_WINDOW;
        if (!w->write(w->device, sector, some, w->block)) return false;
    }
    return true;
}
static void say(uint8_t *to, const char *text) { while (*text) *to++ = (uint8_t)*text++; }

// FAT32 for a card of any size, because the camera cannot start from anything else. One partition 4 MB from the
// beginning with 32 KB in a cluster, and the clusters start at a multiple of 4 MB too, as the SD Association has it for
// such cards. What was there goes first and the partition comes last, so a card that is pulled out has no file system.
static enum kz_written format(struct kz_writer *w)
{
    enum { START = 8192, PER = 64, COPY = 6, FEWEST = 65525, SIGNED = 0xaa55 };
    uint32_t size = w->sectors > START ? w->sectors - START : 0, fat = size / PER / 128 + 1;
    uint32_t front = (32 + 2 * fat + START - 1) / START * START, reserved = front - 2 * fat;
    if (size < front || (size - front) / PER < FEWEST) return KZ_CARD_LOST;
    // Another kind of partition table can take the first 34.
    if (!clear(w, 0, 2 * KZ_WINDOW) || !clear(w, START, front + PER)) return KZ_CARD_LOST;
    store_le(w->block, 4, 0x0ffffff8);
    store_le(w->block + 4, 4, END);
    store_le(w->block + 8, 4, END);                 // the root
    for (unsigned copy = 0; copy < 2; copy++)
        if (!w->write(w->device, START + reserved + copy * fat, 1, w->block)) return KZ_CARD_LOST;
    store_le(w->block, 4, 0);
    store_le(w->block + 4, 4, 0);
    store_le(w->block + 8, 4, 0);
    for (unsigned copy = 0; copy < 2; copy++) {
        uint8_t *b = w->block + copy * COPY * KZ_SECTOR, *info = b + KZ_SECTOR;
        const uint8_t *d = w->date;
        say(b, "\xeb\x58\x90KAIZEN  ");
        store_le(b + 11, 2, KZ_SECTOR);
        b[13] = PER;
        store_le(b + 14, 2, reserved);
        b[16] = 2;
        b[21] = 0xf8;
        b[24] = 63;
        b[26] = 255;
        store_le(b + 28, 4, START);
        store_le(b + 32, 4, size);
        store_le(b + 36, 4, fat);
        b[44] = 2;
        b[48] = 1;
        b[50] = COPY;
        b[64] = 0x80;
        b[66] = 0x29;
        store_le(b + 67, 4, (uint32_t)(d[0] << 4 | d[1]) << 24 | (uint32_t)d[2] << 17 | (uint32_t)d[3] << 12 | (uint32_t)d[4] << 6 | d[5]);
        say(b + 71, "NO NAME    FAT32   ");
        store_le(b + 510, 2, SIGNED);
        store_le(info, 4, 0x41615252);
        store_le(info + 484, 4, 0x61417272);
        store_le(info + 488, 4, (size - front) / PER - 1);
        store_le(info + 492, 4, 2);
        store_le(info + 510, 2, SIGNED);
    }
    if (!w->write(w->device, START, 2 * COPY, w->block)) return KZ_CARD_LOST;
    for (uint32_t i = 0; i < KZ_SECTOR; i++) w->block[i] = 0;
    say(w->block + 447, "\xfe\xff\xff\x0c\xfe\xff\xff");
    store_le(w->block + 454, 4, START);
    store_le(w->block + 458, 4, size);
    store_le(w->block + 510, 2, SIGNED);
    w->from = 0;
    return w->write(w->device, 0, 1, w->block) && mount(w) ? KZ_WRITTEN : KZ_CARD_LOST;
}

enum kz_written kz_erase(struct kz_writer *w)
{
    struct walk to;
    struct stays s;
    uint32_t photos[2] = { 0, 0 }, highest[4] = { 0, 0, 0, 0 }, last = 0;
    w->unread = false;
    if (!mount(w)) return w->unread ? KZ_CARD_LOST : format(w);
    if (walk(w, (const uint32_t[2]){ w->volume.root, 0 }, &to, see_photos, photos) && photos[0] &&
        walk(w, photos, &to, see_folder, highest) && highest[3] &&
        walk(w, highest + 1, &to, see_photo, &last) && last > w->last) w->last = last;
    if (!find_stays(w, &s)) return KZ_CARD_LOST;
    // What stays moves to the front first, while the old entries still follow. Then those go, and at last their clusters.
    if (!write_stays(w, &s, w->volume.ex ? KZ_EX_UNUSED : 0xe5) || !set_link(w, w->volume.root, END) || !flush(w) ||
        !clear_others(w) || !write_stays(w, &s, 0) || !free_others(w, s.runs)) return KZ_CARD_LOST;
    w->from = 0;
    if (!w->volume.info) return KZ_WRITTEN;
    uint8_t *info = look(w, w->volume.info, w->volume.info + 1);
    if (!info) return KZ_CARD_LOST;
    if (get(info, 4) != 0x41615252 || get(info + 484, 4) != 0x61417272) return KZ_WRITTEN;
    store_le(info + 488, 4, w->volume.last - 1 - s.clusters);
    store_le(info + 492, 4, 2);
    changed(w, w->volume.info);
    return flush(w) ? KZ_WRITTEN : KZ_CARD_LOST;
}
