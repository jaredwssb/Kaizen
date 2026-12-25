#include "write.h"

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
        if (!w->read(w->device, sector, count, w->block)) return 0;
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
    store_le(link, 4, (get(link, 4) & 0xf0000000u) | to);        // the upper four bits are not part of it
    changed(w, w->volume.fat + cluster / 128);
    return true;
}

// Free clusters for so many, in the order of the card, as runs. Nothing is written yet.
static enum kz_written find_room(struct kz_writer *w, uint32_t wanted, unsigned *count)
{
    uint32_t at = usable(w, w->from) ? w->from : 2;
    unsigned n = 0;
    for (uint32_t looked = 2; looked <= w->volume.last && wanted; looked++) {
        const uint8_t *link = link_at(w, at);
        if (!link) return KZ_CARD_LOST;
        if (!(get(link, 4) & 0x0fffffffu)) {
            if (n && w->runs[n - 1].first + w->runs[n - 1].count == at) w->runs[n - 1].count++;
            else if (n == KZ_RUNS) return KZ_CARD_FULL;
            else {
                w->runs[n].first = at;
                w->runs[n++].count = 1;
            }
            wanted--;
        }
        at = at == w->volume.last ? 2 : at + 1;
    }
    *count = n;
    return wanted ? KZ_CARD_FULL : KZ_WRITTEN;
}
// Makes one chain of them.
static bool take_room(struct kz_writer *w, unsigned count)
{
    uint32_t used = 0;
    for (unsigned n = 0; n < count; n++) {
        uint32_t first = w->runs[n].first, last = first + w->runs[n].count - 1;
        for (uint32_t c = first; c < last; c++)
            if (!set_link(w, c, c + 1)) return false;
        if (!set_link(w, last, n + 1 < count ? w->runs[n + 1].first : END)) return false;
        used += w->runs[n].count;
        w->from = last + 1;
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
struct walk { uint32_t sector, offset, tail; };
static bool walk(struct kz_writer *w, uint32_t cluster, struct walk *to, void (*each)(const uint8_t *, uint32_t *), uint32_t *found)
{
    *to = (struct walk){ 0, 0, 0 };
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
                if (block[i] != 0xe5 && !(block[i + 11] & LABEL)) each(block + i, found);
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

static enum kz_written new_folder(struct kz_writer *w, uint32_t parent, struct walk *to, const char *text, uint32_t *cluster)
{
    uint8_t entry[ENTRY];
    enum kz_written result = new_cluster(w, cluster);
    if (result) return result;
    // Itself and the one above. The root counts as 0.
    entry_name(w->block, ".          ");
    w->block[11] = DIRECTORY;
    stamp(w, w->block, *cluster);
    entry_name(w->block + ENTRY, "..         ");
    w->block[ENTRY + 11] = DIRECTORY;
    stamp(w, w->block + ENTRY, parent == w->volume.root ? 0 : parent);
    if (!w->write(w->device, sector_of(w, *cluster), 1, w->block)) return KZ_CARD_LOST;
    if (!take_room(w, 1)) return KZ_CARD_LOST;
    entry_name(entry, text);
    entry[11] = DIRECTORY;
    stamp(w, entry, *cluster);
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
    if (same(entry, "DCIM       ", 11) && entry[11] & DIRECTORY) *found = first_of(entry);
}
// The highest folder: its number, where it starts, and whether it is one of Fuji's.
static void see_folder(const uint8_t *entry, uint32_t *found)
{
    uint32_t n = number(entry, 3);
    if (!(entry[11] & DIRECTORY) || n < 100 || n < found[0]) return;
    found[0] = n;
    found[1] = first_of(entry);
    found[2] = same(entry + 3, "_FUJI   ", 8);
}
static void see_photo(const uint8_t *entry, uint32_t *found)
{
    uint32_t n = number(entry + 4, 4);
    if (!(entry[11] & DIRECTORY) && n > *found) *found = n;
}

static bool one_sector(void *writer, uint32_t sector, uint8_t *to)
{
    struct kz_writer *w = writer;
    return w->read(w->device, sector, 1, to);
}

enum kz_written kz_write_begin(struct kz_writer *w, uint32_t *next)
{
    struct walk to;
    uint32_t photos = 0, highest[3] = { 0, 0, 0 }, last = 0;
    enum kz_written result;
    forget(w);
    if (!kz_mount(&w->volume, one_sector, w, w->sectors, w->block)) return KZ_CARD_LOST;
    if (!walk(w, w->volume.root, &to, see_photos, &photos)) return KZ_CARD_LOST;
    if (!photos && (result = new_folder(w, w->volume.root, &to, "DCIM       ", &photos))) return result;
    if (!walk(w, photos, &to, see_folder, highest)) return KZ_CARD_LOST;
    if (highest[2]) {
        struct walk in;
        if (!walk(w, highest[1], &in, see_photo, &last)) return KZ_CARD_LOST;
        if (w->last > last) last = w->last;
    }
    if (!highest[2] || last >= NUMBERS) {
        char text[] = "100_FUJI   ";
        uint32_t n = highest[0] ? highest[0] + 1 : 100, tens = n % 100;
        if (n > 999) return KZ_CARD_FULL;
        last = highest[2] || w->last >= NUMBERS ? 0 : w->last;
        text[0] = (char)('0' + n / 100);
        text[1] = (char)('0' + tens / 10);
        text[2] = (char)('0' + tens % 10);
        if ((result = new_folder(w, photos, &to, text, &highest[1]))) return result;
        highest[0] = n;
    }
    w->folder = highest[0];
    w->cluster = highest[1];
    *next = last + 1;
    return KZ_WRITTEN;
}

enum kz_written kz_write_file(struct kz_writer *w, uint32_t n, const char *extension, const uint8_t *data, uint32_t bytes)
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
    if (!take_room(w, count) || !walk(w, w->cluster, &to, see_photo, &last)) return KZ_CARD_LOST;
    entry_name(entry, "DSCF0000   ");
    for (unsigned i = 7; i > 3; i--, n /= 10) entry[i] = (uint8_t)('0' + n % 10);
    for (unsigned i = 0; i < 3; i++) entry[8 + i] = (uint8_t)extension[i];
    entry[11] = ARCHIVE;
    stamp(w, entry, first);
    store_le(entry + 28, 4, bytes);
    return enter(w, &to, entry);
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
    forget(w);
    if (!kz_mount(&w->volume, one_sector, w, w->sectors, w->block) || w->volume.per_cluster < KZ_RECORDS ||
        !walk(w, w->volume.root, to, see_settings, &cluster) || (cluster && !usable(w, cluster))) return KZ_CARD_LOST;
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
