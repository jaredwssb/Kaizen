#include "card.h"
#include "exfat.h"

static unsigned fat_word(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t dword(const uint8_t *p) { return fat_word(p) | (uint32_t)fat_word(p + 2) << 16; }

static bool valid(const struct kz_card *c, uint32_t cluster)
{
    return cluster >= 2 && cluster <= c->last;
}

static uint32_t next(struct kz_card *c, uint32_t cluster)
{
    uint32_t table = c->fat + cluster / 128;
    if (c->table != table) {
        c->table = 0;
        if (!c->read(c->device, table, c->links)) return 0;
        c->table = table;
    }
    return dword(c->links + cluster % 128 * 4) & (c->ex ? 0xffffffffu : 0x0fffffffu);
}
static uint32_t follow(const struct kz_stream *s) { return s->straight ? s->cluster + 1 : next(s->card, s->cluster); }

static bool match(const uint8_t *entry, const char *name)
{
    for (; *name; name++, entry++)
        if (*entry != (uint8_t)*name) return false;
    return true;
}

static unsigned digits(const uint8_t *p, unsigned n)
{
    unsigned value = 0;
    while (n--) {
        if (*p < '0' || *p > '9') return 0;
        value = value * 10 + *p++ - '0';
    }
    return value;
}

static void insert(struct kz_card *c, struct kz_file file)
{
    unsigned i = 0;
    while (i < c->count && c->files[i].number > file.number) i++;
    if (i == KZ_ALBUM) return;
    if (i < c->count && c->files[i].number == file.number) {
        // RAW+JPEG is one exposure. Prefer the finished JPEG in either directory order.
        if (file.kind == KZ_JPG && c->files[i].kind != KZ_JPG) c->files[i] = file;
        return;
    }
    if (c->count < KZ_ALBUM) c->count++;
    for (unsigned j = c->count - 1; j > i; j--) {
        c->files[j].kind = c->files[j-1].kind;
        c->files[j].first = c->files[j-1].first;
        c->files[j].size = c->files[j-1].size;
        c->files[j].number = c->files[j-1].number;
        c->files[j].memory = c->files[j-1].memory;
        c->files[j].straight = c->files[j-1].straight;
    }
    c->files[i] = file;
}

void kz_add(struct kz_card *c, uint32_t number, const uint8_t *memory, uint32_t size, enum kz_kind kind)
{
    uint32_t newest = c->count ? c->files[0].number : 0;
    number = number ? newest / 10000 * 10000 + number : newest + 1;
    insert(c, (struct kz_file){ number, 0, size, kind, false, memory });
}

// Only descend through root, DCIM and numbered camera folders. A shared
// sector limit bounds work even if directory chains loop or cross-link. A folder with a size is
// that long and does not need the FAT.
static bool directory(struct kz_card *c, uint32_t cluster, uint32_t size, unsigned depth, unsigned folder)
{
    uint8_t buf[KZ_SECTOR];
    struct kz_ex_set set;
    set.left = 0;
    bool straight = size;
    while (valid(c, cluster)) {
        uint32_t start = c->data + (cluster - 2) * c->per_cluster;
        for (unsigned i = 0; i < c->per_cluster; i++) {
            if (!c->budget || !c->read(c->device, start + i, buf)) return false;
            c->budget--;
            for (unsigned j = 0; j < KZ_SECTOR; j += 32) {
                const uint8_t *e = buf + j;
                if (!e[0]) return true;
                if (c->ex) {
                    if (!kz_ex_take(&set, e)) continue;
                    e = set.entry;
                }
                if (e[0] == 0xe5 || e[0] == '.' || (e[11] & 0x0e)) continue;
                uint32_t first = (uint32_t)fat_word(e + 20) << 16 | fat_word(e + 26);
                if (!valid(c, first)) continue;
                if (e[11] & 16) {
                    unsigned id = digits(e, 3);
                    if ((!depth && match(e, "DCIM       ")) || (depth == 1 && id >= 100))
                        if (!directory(c, first, c->ex ? dword(e + 28) : 0, depth + 1, id)) return false;
                } else if (depth == 2 && (match(e + 8, "JPG") || match(e + 8, "RAF") || match(e + 8, "DNG"))) {
                    unsigned id = digits(e + 4, 4);
                    uint32_t bytes = dword(e + 28);
                    if (id && bytes && bytes <= 64u * 1024 * 1024)
                        insert(c, (struct kz_file){ folder * 10000 + id, first, bytes,
                                                    e[8] == 'R' ? KZ_RAF : e[8] == 'D' ? KZ_DNG : KZ_JPG, c->ex && set.straight, 0 });
                }
            }
        }
        if (straight) {
            uint32_t one = c->per_cluster * KZ_SECTOR;
            if (size <= one) return true;
            size -= one;
            cluster++;
        } else {
            cluster = next(c, cluster);
        }
    }
    return cluster >= 0x0ffffff8u;
}

static bool mount_ex(struct kz_volume *v, uint32_t base, uint32_t sectors, const uint8_t *b)
{
    uint32_t size = dword(b + 72), offset = dword(b + 80), fat = dword(b + 84), heap = dword(b + 88), clusters = dword(b + 92);
    unsigned shift = b[109];
    if (fat_word(b + 510) != 0xaa55 || dword(b + 76) || size > sectors || b[105] != 1 || b[108] != 9 || shift > 16 || b[110] != 1 ||
        offset < 24 || offset >= size || fat > size - offset || heap < offset + fat || heap >= size || !clusters ||
        clusters > (size - heap) >> shift || clusters > 0x0fffffee || fat <= (clusters + 1) / 128) return false;
    *v = (struct kz_volume){ base + offset, fat, 1, base + heap, 1u << shift, 0, dword(b + 96), clusters + 1, true };
    return v->root >= 2 && v->root <= v->last;
}

bool kz_mount(struct kz_volume *v, kz_read_block read, void *device, uint32_t sectors, uint8_t *b)
{
    if (!sectors || !read(device, 0, b) || fat_word(b + 510) != 0xaa55) return false;
    uint32_t base = 0;
    if (!match(b + 3, "EXFAT   ") && (fat_word(b + 11) != 512 || !b[13])) {
        base = dword(b + 454);
        uint32_t length = dword(b + 458);
        if (!base || base >= sectors || !length || length > sectors - base ||
            !read(device, base, b)) return false;
        sectors = length;
    }
    if (match(b + 3, "EXFAT   ")) return mount_ex(v, base, sectors, b);
    uint32_t reserved = fat_word(b + 14), copies = b[16], fat = dword(b + 36);
    uint32_t size = dword(b + 32), root = dword(b + 44), spc = b[13], info = fat_word(b + 48);
    if (fat_word(b + 510) != 0xaa55 || fat_word(b + 11) != 512 || fat_word(b + 17) || fat_word(b + 22) ||
        !spc || spc > 128 || (spc & (spc - 1)) || !reserved || !copies || copies > 2 ||
        size > sectors || reserved >= size || !fat || fat > ((size - reserved) >> (copies - 1)))
        return false;
    uint32_t offset = reserved + copies * fat;
    if (offset >= size) return false;
    uint32_t clusters = size - offset;
    for (unsigned n = spc; n > 1; n >>= 1) clusters >>= 1;
    if (clusters < 65525 || clusters > 0x0fffffee || fat <= (clusters + 1) / 128) return false;
    *v = (struct kz_volume){ base + reserved, fat, copies, base + offset, spc,
                             info && info < reserved ? base + info : 0, root, clusters + 1, false };
    return root >= 2 && root <= v->last;
}

bool kz_scan(struct kz_card *c, kz_read_block read, void *device, uint32_t sectors)
{
    uint8_t b[KZ_SECTOR];
    struct kz_volume v;
    c->count = 0;
    c->read = read;
    c->device = device;
    c->budget = 4096;
    c->table = 0;
    if (!kz_mount(&v, read, device, sectors, b)) return false;
    c->fat = v.fat;
    c->data = v.data;
    c->per_cluster = v.per_cluster;
    c->last = v.last;
    c->ex = v.ex;
    if (!directory(c, v.root, 0, 0, 0)) {
        c->count = 0;
        return false;
    }
    return true;
}

bool kz_open(struct kz_stream *s, struct kz_card *c, unsigned index)
{
    if (index >= c->count) return false;
    s->card = c;
    s->memory = c->files[index].memory;
    s->cluster = c->files[index].first;
    s->straight = c->files[index].straight;
    s->remaining = c->files[index].size;
    s->sector = 0;
    s->pos = KZ_SECTOR;
    return true;
}

static bool fill(struct kz_stream *s)
{
    struct kz_card *c = s->card;
    if (s->pos < KZ_SECTOR) return true;
    if (s->memory) {
        for (unsigned i = 0; i < KZ_SECTOR; i++) s->block[i] = s->memory[s->sector * KZ_SECTOR + i];
        s->sector++;
        s->pos = 0;
        return true;
    }
    if (s->sector == c->per_cluster) {
        s->cluster = follow(s);
        s->sector = 0;
    }
    if (!valid(c, s->cluster)) return false;
    uint32_t lba = c->data + (s->cluster - 2) * c->per_cluster + s->sector;
    if (!c->read(c->device, lba, s->block)) return false;
    s->sector++;
    s->pos = 0;
    return true;
}

unsigned kz_block(struct kz_stream *s, const uint8_t **data)
{
    if (!s->remaining || !fill(s)) return 0;
    unsigned n = KZ_SECTOR - s->pos;
    if (n > s->remaining) n = s->remaining;
    *data = s->block + s->pos;
    s->pos += n;
    s->remaining -= n;
    return n;
}

unsigned kz_read(struct kz_stream *s, uint8_t *dst, unsigned n)
{
    unsigned done = 0;
    if (n > s->remaining) n = s->remaining;
    while (done < n) {
        if (!fill(s)) break;
        unsigned take = KZ_SECTOR - s->pos;
        if (take > n - done) take = n - done;
        if (dst)
            for (unsigned i = 0; i < take; i++) dst[done + i] = s->block[s->pos + i];
        done += take;
        s->pos += take;
        s->remaining -= take;
    }
    return done;
}

bool kz_skip(struct kz_stream *s, uint32_t n)
{
    struct kz_card *c = s->card;
    uint32_t here = KZ_SECTOR - s->pos;
    if (n > s->remaining) return false;
    if (n <= here) {
        s->pos += n;
        s->remaining -= n;
        return true;
    }
    n -= here;
    s->remaining -= here + n / KZ_SECTOR * KZ_SECTOR;
    s->pos = KZ_SECTOR;
    s->sector += n / KZ_SECTOR;
    for (; !s->memory && s->sector > c->per_cluster; s->sector -= c->per_cluster) {
        if (!valid(c, s->cluster)) return false;
        s->cluster = follow(s);
    }
    n %= KZ_SECTOR;
    return kz_read(s, 0, n) == n;
}

uint8_t *kz_load(struct kz_stream *s, uint8_t *to, uint32_t room, kz_read_run run)
{
    struct kz_card *c = s->card;
    uint32_t here = KZ_SECTOR - s->pos, size = s->remaining;
    s->remaining = 0;
    if (here > size) here = size;
    uint32_t left = (size - here + KZ_SECTOR - 1) / KZ_SECTOR;
    if (s->memory || left > room / KZ_SECTOR) return 0;
    uint8_t *start = to - here;
    for (unsigned i = 0; i < here; i++) start[i] = s->block[s->pos + i];
    while (left) {
        if (s->sector == c->per_cluster) {
            s->cluster = follow(s);
            s->sector = 0;
        }
        if (!valid(c, s->cluster)) return 0;
        uint32_t sector = c->data + (s->cluster - 2) * c->per_cluster + s->sector, count = c->per_cluster - s->sector;
        s->sector = c->per_cluster;
        for (; count < left && follow(s) == s->cluster + 1 && valid(c, s->cluster + 1); s->cluster++)
            count += c->per_cluster;
        if (count > left) count = left;
        if (!run(c->device, sector, count, to)) return 0;
        to += count * KZ_SECTOR;
        left -= count;
    }
    return start;
}
