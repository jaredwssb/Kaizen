#include "media/calendar.h"
#include "media/write.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A small FAT32 card in memory, and a check of it that shares no code with the writer.
enum { PART = 2048, RESERVED = 32, FAT = 520, SPC = 4, CLUSTERS = 66000, DATA = PART + RESERVED + 2 * FAT,
       SECTORS = DATA + CLUSTERS * SPC };
static uint8_t *card;
static unsigned long writes, allowed;           // sectors written so far, and how many may be

static void set(uint8_t *p, unsigned n, uint32_t v) { while (n--) { *p++ = (uint8_t)v; v >>= 8; } }
static uint32_t at(const uint8_t *p, unsigned n) { uint32_t v = 0; while (n--) v = v << 8 | p[n]; return v; }
static uint8_t *link_of(unsigned copy, uint32_t c) { return card + (size_t)(PART + RESERVED + copy * FAT) * 512 + c * 4; }
static uint8_t *cluster(uint32_t c) { return card + (size_t)(DATA + (c - 2) * SPC) * 512; }
static void link_both(uint32_t c, uint32_t to) { for (unsigned i = 0; i < 2; i++) set(link_of(i, c), 4, to); }

static bool read_run(void *device, uint32_t sector, uint32_t count, uint8_t *to)
{
    (void)device;
    assert(count && count <= SECTORS && sector <= SECTORS - count);
    memcpy(to, card + (size_t)sector * 512, (size_t)count * 512);
    return true;
}
static bool write_run(void *device, uint32_t sector, uint32_t count, const uint8_t *from)
{
    (void)device;
    assert(count && sector > PART && count <= SECTORS && sector <= SECTORS - count);
    // A card that is pulled out in the middle has the first part.
    uint32_t now = writes + count > allowed ? (uint32_t)(allowed - writes) : count;
    memcpy(card + (size_t)sector * 512, from, (size_t)now * 512);
    writes += now;
    return now == count;
}

static void format(bool folders, uint32_t free)
{
    memset(card, 0, (size_t)SECTORS * 512);
    set(card + 454, 4, PART);
    set(card + 458, 4, SECTORS - PART);
    set(card + 510, 2, 0xaa55);
    uint8_t *b = card + PART * 512, *info = b + 512;
    set(b + 11, 2, 512);
    b[13] = SPC;
    set(b + 14, 2, RESERVED);
    b[16] = 2;
    set(b + 32, 4, SECTORS - PART);
    set(b + 36, 4, FAT);
    set(b + 44, 4, 2);
    set(b + 48, 2, 1);
    set(b + 510, 2, 0xaa55);
    set(info, 4, 0x41615252);
    set(info + 484, 4, 0x61417272);
    set(info + 488, 4, free);
    link_both(0, 0x0ffffff8);
    link_both(1, 0x0fffffff);
    link_both(2, 0x0fffffff);
    memcpy(cluster(2), "KAIZEN     \x08", 12);
    if (!folders) return;
    memcpy(cluster(2) + 32, "DCIM       \x10", 12);
    set(cluster(2) + 32 + 26, 2, 3);
    link_both(3, 0x0fffffff);
    memcpy(cluster(3), "103_FUJI   \x10", 12);
    set(cluster(3) + 26, 2, 4);
    memcpy(cluster(3) + 32, "101CANON   \x10", 12);
    set(cluster(3) + 32 + 26, 2, 5);
    link_both(4, 0x0fffffff);
    link_both(5, 0x0fffffff);
}

static unsigned used, files;
static char names[64][12];
static uint32_t firsts[64], sizes[64];
static void check_folder(uint32_t c, unsigned depth)
{
    bool over = false;
    for (;;) {
        for (uint8_t *e = cluster(c); e < cluster(c) + SPC * 512; e += 32) {
            if (!e[0]) over = true;
            else assert(!over);
            if (over || e[0] == 0xe5 || e[0] == '.' || e[11] & 8) continue;
            uint32_t first = at(e + 20, 2) << 16 | at(e + 26, 2), size = at(e + 28, 4), n = 0;
            assert(first > 2 && first < CLUSTERS + 2 && depth < 3);
            for (uint32_t i = first; i < 0x0ffffff8; i = at(link_of(0, i), 4), n++) {
                assert(i > 2 && i < CLUSTERS + 2 && !(link_of(1, i)[3] & 0x80));
                set(link_of(1, i) + 3, 1, 0x80);        // seen: no two files share it
            }
            used += n;
            if (e[11] & 16) check_folder(first, depth + 1);
            else {
                assert(n == (size + SPC * 512 - 1) / (SPC * 512));
                memcpy(names[files % 64], e, 11);
                firsts[files % 64] = first;
                sizes[files++ % 64] = size;
            }
        }
        if (at(link_of(0, c), 4) >= 0x0ffffff8) return;
        c = at(link_of(0, c), 4);
    }
}
// Returns how many clusters belong to nothing, which a write that was cut off may leave.
static unsigned check(void)
{
    unsigned all = 0;
    assert(!memcmp(link_of(0, 0), link_of(1, 0), FAT * 512) || writes == allowed);
    memcpy(link_of(1, 0), link_of(0, 0), FAT * 512);
    used = 1;
    files = 0;
    for (uint32_t c = at(link_of(0, 2), 4); c < 0x0ffffff8; c = at(link_of(0, c), 4)) used++;
    check_folder(2, 0);
    for (uint32_t c = 2; c < CLUSTERS + 2; c++) all += at(link_of(0, c), 4) != 0;
    memcpy(link_of(1, 0), link_of(0, 0), FAT * 512);
    return all - used;
}
static bool holds(unsigned file, const uint8_t *data)
{
    uint32_t c = firsts[file], left = sizes[file];
    for (; left; c = at(link_of(0, c), 4)) {
        uint32_t n = left < SPC * 512 ? left : SPC * 512;
        if (memcmp(cluster(c), data, n)) return false;
        data += n;
        left -= n;
    }
    return true;
}

static struct kz_writer w;
static void start(uint32_t last)
{
    memset(&w, 0, sizeof w);
    w = (struct kz_writer){ .read = read_run, .write = write_run, .sectors = SECTORS, .last = last, .date = { 26, 12, 25, 13, 45, 31 } };
    writes = 0;
    allowed = ~0ul;
}

static struct kz_settings wish(unsigned i)
{
    return (struct kz_settings){ { (uint8_t)(i % 7), (uint8_t)(i / 7 % 7), (uint8_t)(i % 3), (uint8_t)(i % KZ_FRAMES) }, { (uint8_t)((i + 1) % 3), (int8_t)(i % 5) - 2 }, 0 };
}

// Records as they are on cards, byte by byte, so that no later Kaizen takes one for something else.
static void old_record(uint8_t *record, char version, uint8_t count, const uint8_t choices[7])
{
    uint32_t hash = 0x811c9dc5u;
    memset(record, 0, KZ_RECORD);
    memcpy(record, "KAIZEN ", 7);
    record[7] = (uint8_t)version;
    record[8] = count;
    memcpy(record + 12, choices, 7);
    for (unsigned i = 0; i < KZ_RECORD - 4; i++) hash = (hash ^ record[i]) * 0x01000193u;
    set(record + KZ_RECORD - 4, 4, hash);
}
static void kept_records(void)
{
    static const char *const drives[] = { "One", "Burst", "2 s", "10 s" };
    uint8_t records[2 * KZ_RECORD], made[KZ_RECORD];
    for (uint8_t drive = 0; drive < 5; drive++) {
        const uint8_t choices[7] = { 5, 4, drive, 2, 1, 0x39, 0x30 };       // Silver, 1600, RAW and JPEG, a bit darker, 12345
        for (char version = '1'; version <= '2'; version++)
            for (unsigned place = 0; place < 2; place++) {
                struct kz_settings seen = { { 0, 0, KZ_IN_10_S }, { 0, 0 }, 0 };
                memset(records, 0, sizeof records);
                old_record(records + place * KZ_RECORD, version, 7, choices);
                assert(kz_settings_read(records, &seen) == 7 && seen.last == 12345 && seen.setup.files == 2 && seen.setup.brightness == -1);
                assert(!strcmp(kz_choice_name(KZ_LOOK, seen.choice[KZ_LOOK]), "Silver") && !strcmp(kz_choice_name(KZ_ISO, seen.choice[KZ_ISO]), "1600"));
                const char *expected = version == '1' ? (drive == 3 ? "10 s" : "One") : drive > 3 ? "10 s" : drives[drive];
                assert(!strcmp(kz_choice_name(KZ_DRIVE, seen.choice[KZ_DRIVE]), expected));
                if (version == '1' || drive > 3) continue;
                kz_settings_write(made, &seen, 7);
                assert(!memcmp(made, records + place * KZ_RECORD, KZ_RECORD));
            }
        // The first change replaces the older record. If that is cut off, the older one still counts.
        struct kz_settings now = wish(4), seen = now;
        old_record(records, '1', 7, choices);
        kz_settings_write(records + KZ_RECORD, &now, 8);
        assert(kz_settings_read(records, &seen) == 8 && kz_same_settings(&seen, &now) && seen.choice[KZ_DRIVE] == KZ_BURST);
        records[KZ_RECORD + 100] ^= 1;
        assert(kz_settings_read(records, &seen) == 7 && seen.choice[KZ_LOOK] == 5 && seen.choice[KZ_DRIVE] == (drive == 3 ? KZ_IN_10_S : KZ_ONE));
        // One from later, or from somebody else.
        for (const char *version = "03 "; *version; version++) {
            old_record(records, *version, 7, choices);
            assert(!kz_settings_read(records, &seen));
        }
    }
}

// What Kaizen remembers, next to photos. Returns how many cards were pulled out.
static unsigned settings(void)
{
    static uint8_t before[SPC * 512], photo[512 * 9];
    struct kz_settings s = wish(4), seen;
    uint32_t n;
    unsigned cut = 0;
    kept_records();
    format(false, 65000);
    start(0);
    assert(!kz_recall(&w, &s) && kz_same_settings(&s, &(struct kz_settings){ { 4, 0, 1, KZ_XPAN }, { 2, 2 }, 0 }) && !writes);
    for (unsigned i = 0; i < 300; i++) {
        s = wish(i);
        writes = 0;
        assert(kz_keep(&w, &s) == KZ_WRITTEN && (!i || writes == 1));
        assert(kz_recall(&w, &seen) && kz_same_settings(&s, &seen));
        if (i == 5) assert(kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "JPG", photo, sizeof photo) == KZ_WRITTEN);
    }
    assert(!check() && files == 2 && !strcmp(names[0], "KAIZEN  SET") && sizes[0] == 1024);
    // A damaged record: the one before it. A choice from a later Kaizen: what was there.
    uint8_t *newest = cluster(firsts[0]) + 300 % 2 * 512;
    newest[14] ^= 1;
    s = wish(298);
    assert(kz_recall(&w, &seen) && kz_same_settings(&s, &seen));
    s = wish(1);
    s.choice[KZ_LOOK] = 200;
    assert(kz_keep(&w, &s) == KZ_WRITTEN);
    seen = wish(2);
    assert(kz_recall(&w, &seen) && seen.choice[KZ_LOOK] == 2 && seen.setup.files == 2 && seen.choice[KZ_ISO] == s.choice[KZ_ISO]);
    memset(cluster(firsts[0]), 0xff, 1024);
    assert(!kz_recall(&w, &seen) && kz_keep(&w, &s) == KZ_WRITTEN && kz_recall(&w, &seen));

    // Pulled out while it makes the file, or while it changes it: what was there, or what is new.
    for (unsigned made = 0; made < 2; made++) {
        bool done = false;
        for (unsigned most = 0; !done; most++, cut += !done) {
            struct kz_settings old = wish(30), new = wish(41);
            format(true, 65000);
            start(0);
            if (made) assert(kz_keep(&w, &old) == KZ_WRITTEN);
            memcpy(before, cluster(3), sizeof before);
            writes = 0;
            allowed = most;
            done = kz_keep(&w, &new) == KZ_WRITTEN;
            assert(check() <= 1 && files == (made || done) && !memcmp(before, cluster(3), sizeof before));
            seen = old;
            assert(kz_recall(&w, &seen) == (made || done) && kz_same_settings(&seen, done ? &new : &old));
        }
    }
    // No room for the file.
    format(true, 0xffffffff);
    for (uint32_t c = 6; c < CLUSTERS + 2; c++) link_both(c, 0x0fffffff);
    start(0);
    assert(kz_keep(&w, &s) == KZ_CARD_FULL && !writes);
    return cut;
}

// The same on exFAT, with a volume of its own: 4 KB clusters, so 40 files fill a folder.
enum { EX_SPC = 8, EX_FAT = 24, EX_FATS = 16, EX_DATA = 48, EX_CLUSTERS = 1500, EX_MAP = 2, EX_ROOT = 4, EX_DCIM = 5, EX_FOLDER = 6,
       EX_SIZE = EX_SPC * 512 };
static uint8_t *ex_cluster(uint32_t c) { return card + (size_t)(PART + EX_DATA + (c - 2) * EX_SPC) * 512; }
static uint8_t *ex_link(uint32_t c) { return card + (size_t)(PART + EX_FAT) * 512 + c * 4; }
static bool ex_taken(uint32_t c) { return ex_cluster(EX_MAP)[(c - 2) / 8] >> (c - 2) % 8 & 1; }
static void ex_take(uint32_t c) { ex_cluster(EX_MAP)[(c - 2) / 8] |= (uint8_t)(1 << (c - 2) % 8); }
static uint32_t ex_sum(const uint8_t *p, unsigned n, unsigned skip)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i < n; i++)
        if (!skip || (i != 2 && i != 3)) sum = ((sum << 15 | sum >> 1) + p[i]) & 0xffff;
    return sum;
}
static void ex_set(uint8_t *e, const char *name, unsigned kind, unsigned flags, uint32_t first, uint32_t size)
{
    uint8_t upper[64] = { 0 };
    unsigned n = (unsigned)strlen(name), names = (n + 14) / 15;
    memset(e, 0, 64 + 32 * names);
    e[0] = 0x85;
    e[1] = (uint8_t)(1 + names);
    e[4] = (uint8_t)kind;
    e[32] = 0xc0;
    e[33] = (uint8_t)flags;
    e[35] = (uint8_t)n;
    set(e + 40, 4, size);
    set(e + 52, 4, first);
    set(e + 56, 4, size);
    for (unsigned i = 0; i < n; i++) {
        e[64 + i / 15 * 32] = 0xc1;
        e[66 + i / 15 * 32 + i % 15 * 2] = (uint8_t)name[i];
        upper[2 * i] = (uint8_t)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]);
    }
    set(e + 36, 2, ex_sum(upper, 2 * n, 0));
    set(e + 2, 2, ex_sum(e, 64 + 32 * names, 1));
}
static void ex_format(bool folders)
{
    memset(card, 0, (size_t)(PART + EX_DATA + EX_CLUSTERS * EX_SPC) * 512);
    set(card + 454, 4, PART);
    set(card + 458, 4, SECTORS - PART);
    set(card + 510, 2, 0xaa55);
    uint8_t *b = card + PART * 512, *root = ex_cluster(EX_ROOT);
    memcpy(b, "\xeb\x76\x90" "EXFAT   ", 11);
    set(b + 64, 4, PART);
    set(b + 72, 4, SECTORS - PART);
    set(b + 80, 4, EX_FAT);
    set(b + 84, 4, EX_FATS);
    set(b + 88, 4, EX_DATA);
    set(b + 92, 4, EX_CLUSTERS);
    set(b + 96, 4, EX_ROOT);
    set(b + 104, 2, 0x100);
    memcpy(b + 108, "\x09\x03\x01\x80\xff", 5);
    set(b + 510, 2, 0xaa55);
    set(ex_link(0), 4, 0xfffffff8);
    for (uint32_t c = 1; c < 5; c++) set(ex_link(c), 4, 0xffffffff);
    for (uint32_t c = 2; c < 5; c++) ex_take(c);
    memcpy(root, "\x83\x02K\0Z\0", 6);
    root[32] = 0x81;
    set(root + 52, 4, EX_MAP);
    set(root + 56, 4, (EX_CLUSTERS + 7) / 8);
    root[64] = 0x82;
    set(root + 84, 4, 3);
    set(root + 88, 4, 256);
    if (!folders) return;
    ex_set(root + 96, "dcim", 0x10, 3, EX_DCIM, EX_SIZE);
    ex_set(ex_cluster(EX_DCIM), "103_FUJI", 0x10, 1, EX_FOLDER, EX_SIZE);
    ex_set(ex_cluster(EX_DCIM) + 96, "Somebody's photos", 0x10, 3, 7, EX_SIZE);
    set(ex_link(EX_FOLDER), 4, 0xffffffff);
    for (uint32_t c = 5; c < 8; c++) ex_take(c);
}
static uint8_t ex_owner[EX_CLUSTERS + 2];
static bool ex_straight[64];
static void ex_folder(uint32_t first, uint32_t size, bool straight, unsigned depth)
{
    bool over = false;
    unsigned left = size / EX_SIZE;
    for (uint32_t c = first;; c = straight ? c + 1 : at(ex_link(c), 4)) {
        if (straight ? !left-- : c == 0xffffffff) return;
        for (uint8_t *e = ex_cluster(c); e < ex_cluster(c) + EX_SIZE; e += 32) {
            if (!e[0]) over = true;
            assert(!over || !e[0]);
            if (e[0] != 0x85) {
                assert(!(e[0] & 0x80) || (!depth && e[0] < 0x84));
                continue;
            }
            char name[13] = "";
            uint8_t upper[24] = { 0 };
            unsigned n = e[35], total = (e[1] + 1u) * 32;
            assert(at(e + 2, 2) == ex_sum(e, total, 1) && e[32] == 0xc0 && e[64] == 0xc1 && at(e + 40, 4) == at(e + 56, 4));
            assert(total > 96 || (e - card) % 512 <= 512 - 96 || first == EX_ROOT || first == EX_DCIM);
            for (unsigned i = 0; n < 13 && i < n; i++) {
                name[i] = (char)e[66 + 2 * i];
                upper[2 * i] = (uint8_t)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]);
            }
            assert(n > 12 || at(e + 36, 2) == ex_sum(upper, 2 * n, 0));
            uint32_t file = at(e + 52, 4), bytes = at(e + 56, 4), clusters = 0;
            bool flat = e[33] & 2, inside = e[4] & 0x10;
            for (uint32_t i = file; clusters < (bytes + EX_SIZE - 1) / EX_SIZE; clusters++, i = flat ? i + 1 : at(ex_link(i), 4)) {
                assert(i >= 2 && i < EX_CLUSTERS + 2 && ex_taken(i) && !ex_owner[i]);
                ex_owner[i] = 1;
                if (!flat && clusters + 1 == (bytes + EX_SIZE - 1) / EX_SIZE) assert(at(ex_link(i), 4) == 0xffffffff);
            }
            e += total - 32;
            if (inside) {
                ex_folder(file, bytes, flat, depth + 1);
            } else {
                snprintf(names[files % 64], 12, "%.11s", name);
                ex_straight[files % 64] = flat;
                firsts[files % 64] = file;
                sizes[files++ % 64] = bytes;
            }
        }
    }
}
static unsigned ex_check(void)
{
    unsigned loose = 0;
    memset(ex_owner, 0, sizeof ex_owner);
    files = 0;
    ex_owner[2] = ex_owner[3] = ex_owner[4] = 1;
    ex_folder(EX_ROOT, 0, false, 0);
    for (uint32_t c = 2; c < EX_CLUSTERS + 2; c++) loose += ex_taken(c) && !ex_owner[c];
    return loose;
}
static bool ex_holds(unsigned file, const uint8_t *data)
{
    uint32_t c = firsts[file], left = sizes[file];
    for (; left; c = ex_straight[file] ? c + 1 : at(ex_link(c), 4)) {
        uint32_t n = left < EX_SIZE ? left : EX_SIZE;
        if (memcmp(ex_cluster(c), data, n)) return false;
        data += n;
        left -= n;
    }
    return true;
}
static bool read_one(void *device, uint32_t sector, uint8_t *to) { return read_run(device, sector, 1, to); }

// Recreate the writer between each phase, including between the two final
// files and after a failed unlink. Number rollover puts job two in another folder.
static void queue_test(const uint8_t *data, bool ex, bool fragmented)
{
    enum { SIZE = 32 * KZ_SECTOR };
    struct kz_pending p;
    uint8_t copy[SIZE];
    uint32_t n, stored;
    if (ex) ex_format(true);
    else format(true, 65000);
    if (fragmented) {
        for (unsigned c = 10; c < 150; c += 2) {
            if (ex) ex_take(c);
            else link_both(c, 0x0fffffff);
        }
    }
    unsigned lost = ex ? ex_check() : check();
    start(9998);
    assert(!kz_stage_begin(&w, &n, SIZE + 5000) && n == 9999);
    allowed = writes + 10;
    assert(kz_write_file(&w, n, "KZQ", data, SIZE) == KZ_CARD_LOST);
    start(9998);
    assert(kz_pending_read(&w, &p, copy, SIZE) && !p.number);
    assert(!kz_stage_begin(&w, &n, SIZE + 5000) && n == 9999 && !kz_write_file(&w, n, "KZQ", data, SIZE));
    assert(!kz_stage_begin(&w, &n, SIZE + 5000) && n == 1 && !kz_write_file(&w, n, "KZQ", data + 512, SIZE));
    start(0);
    assert(!kz_pending_read(&w, &p, copy, SIZE - 512));
    assert(kz_pending_read(&w, &p, copy, SIZE) && p.folder == 103 && p.number == 9999 && !memcmp(copy, data, SIZE));
    assert(p.straight == (ex && !fragmented));
    assert(kz_pending_open(&w, &p, &stored) && !stored);
    allowed = writes + 1;
    assert(kz_write_file(&w, p.number, "JPG", data, 5000) == KZ_CARD_LOST);
    start(0);
    assert(kz_pending_open(&w, &p, &stored) && !stored);
    assert(!kz_write_file(&w, p.number, "JPG", data, 5000));
    start(0);
    assert(!kz_pending_finish(&w, &p, 3));
    assert(kz_pending_open(&w, &p, &stored) && stored == 1);
    assert(kz_pending_matches(&w, p.number, 0, data, 5000));
    assert(!kz_pending_matches(&w, p.number, 0, data + 1, 5000));
    assert(!kz_pending_matches(&w, p.number, 0, data, 4999));
    assert(!kz_write_file(&w, p.number, "DNG", data, SIZE));
    allowed = writes;
    assert(!kz_pending_finish(&w, &p, 3));
    start(0);
    assert(kz_pending_read(&w, &p, copy, SIZE) && p.number == 9999 && !memcmp(copy, data, SIZE));
    assert(kz_pending_open(&w, &p, &stored) && stored == 3);
    assert(kz_pending_finish(&w, &p, 3) && !kz_pending_finish(&w, &p, 3));
    assert(kz_pending_read(&w, &p, copy, SIZE) && p.folder == 104 && p.number == 1 && !memcmp(copy, data + 512, SIZE));
    assert(kz_pending_open(&w, &p, &stored) && !stored);
    assert(!kz_write_file(&w, p.number, "JPG", data, 5000) && kz_pending_finish(&w, &p, 1));
    assert(kz_pending_read(&w, &p, copy, SIZE) && !p.number);
    assert((ex ? ex_check() : check()) == lost && files == 3);
    if (!ex) assert(at(card + (PART + 1) * 512 + 488, 4) == 65000 - (used - 4));
    // Restart after publishing the JPEG but failing to retire the tagged file.
    for (unsigned dng = 0; dng < 2; dng++) {
        uint32_t bytes = dng ? SIZE : SIZE - 137;
        start(0);
        assert(!kz_stage_begin(&w, &n, 5000) && n == 2 + dng);
        assert(!kz_stage_file(&w, n, dng, data, bytes));
        start(0);
        assert(kz_pending_find(&w, &p) && p.number == n && p.bytes == bytes);
        assert(p.source == (dng ? KZ_MARKED_DNG : KZ_MARKED_JPEG));
        assert(!kz_pending_load(&w, &p, copy, SIZE - 512));
        assert(kz_pending_load(&w, &p, copy, SIZE) && !memcmp(copy, data, bytes));
        assert(kz_pending_open(&w, &p, &stored) && !stored);
        assert(!kz_pending_finish(&w, &p, 1));
        assert(!kz_write_file(&w, n, "JPG", data + 512, 5000));
        allowed = writes;
        assert(!kz_pending_finish(&w, &p, 1));
        start(0);
        assert(kz_pending_open(&w, &p, &stored) && stored == 1);
        assert(kz_pending_matches(&w, n, 0, data + 512, 5000));
        assert(kz_pending_finish(&w, &p, 1));
        start(0);
        assert(kz_pending_find(&w, &p) && !p.number);
        assert((ex ? ex_check() : check()) == lost && files == (dng ? 6 : 4));
        if (dng) {
            unsigned i = 0;
            while (i < files && strcmp(names[i], ex ? "DSCF0003.DN" : "DSCF0003DNG")) i++;
            assert(i < files && (ex ? ex_holds(i, data) : holds(i, data)));
        }
    }
}

// Returns how many cards were pulled out.
static unsigned ex_test(const uint8_t *data, uint32_t bytes)
{
    static struct kz_card review;
    struct kz_stream s;
    struct kz_settings kept = wish(9), seen;
    static uint8_t copy[300000 + 1024];
    uint32_t n;
    ex_format(false);
    start(41);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 42 && w.folder == 100);
    assert(kz_write_file(&w, n, "JPG", data, bytes) == KZ_WRITTEN && kz_write_file(&w, n, "DNG", data + 512, bytes - 700) == KZ_WRITTEN);
    assert(!ex_check() && files == 2 && !strcmp(names[0], "DSCF0042.JP") && ex_holds(0, data) && ex_holds(1, data + 512) && ex_straight[0]);
    const uint8_t *entry = ex_cluster(w.place[0]);
    assert(at(entry + 8, 4) == (((46u << 9 | 12 << 5 | 25) << 16) | (13 << 11 | 45 << 5 | 15)) && entry[4] == 0x20);
    for (unsigned i = 0; i < 40; i++) {
        kept = wish(i);
        assert(kz_keep(&w, &kept) == KZ_WRITTEN && kz_recall(&w, &seen) && kz_same_settings(&kept, &seen));
    }
    assert(!ex_check() && files == 3);

    // Other names, a folder that uses the FAT, and holes: a file in pieces needs the FAT too.
    ex_format(true);
    uint8_t *folder = ex_cluster(EX_FOLDER);
    ex_set(folder, "dscf0007.raf", 0x20, 3, 8, 100);
    ex_set(folder + 96, "._DSCF0900.JPG", 0x20, 3, 9, 100);
    folder[96] = 5;                                     // deleted, with the rest of its entries
    folder[128] = 0x40;
    folder[160] = 0x41;
    ex_take(8);
    for (uint32_t c = 9; c < 900; c += c % 3 ? 2 : 1) ex_take(c);
    start(3);
    unsigned lost = ex_check();
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 8 && w.folder == 103);
    assert(kz_write_file(&w, n, "JPG", data, bytes) == KZ_WRITTEN && ex_check() == lost && files == 2);
    assert(!strcmp(names[1], "DSCF0008.JP") && !ex_straight[1] && ex_holds(1, data) && folder[96] == 0x85);
    assert(kz_scan(&review, read_one, 0, SECTORS) && review.count == 2 && review.files[0].number == 1030008 && !review.files[0].straight &&
           review.files[1].straight && review.files[1].kind == KZ_RAF);
    assert(kz_open(&s, &review, 0) && kz_read(&s, copy, bytes) == bytes && !memcmp(copy, data, bytes));
    assert(kz_open(&s, &review, 0) && kz_load(&s, copy + 512, sizeof copy - 512, read_run) == copy + 512 && !memcmp(copy + 512, data, bytes));

    // A full folder: the next number is in the next one. No photo has its two files in different ones.
    ex_format(true);
    start(0);
    for (unsigned i = 1; i <= 60; i++) {
        assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == i && w.folder == 103 + (i > 20) + (i > 40));
        assert(kz_write_file(&w, n, "JPG", data + i, 5000) == KZ_WRITTEN && kz_write_file(&w, n, "DNG", data + 2 * i, 5000) == KZ_WRITTEN);
    }
    assert(!ex_check() && files == 120 && kz_scan(&review, read_one, 0, SECTORS) && review.count == 60);
    for (unsigned i = 0; i < 60; i++)
        assert(kz_open(&s, &review, i) && kz_read(&s, copy, 5000) == 5000 && !memcmp(copy, data + (60 - i), 5000));

    // Pulled out after any number of sectors.
    unsigned cut = 0;
    unsigned long all = 0;
    for (unsigned pieces = 0; pieces < 2; pieces++, all = 0)
        for (unsigned long most = 0; !all || most <= all; most += most < 90 || most + 60 > all ? 1 : 97) {
            ex_format(pieces);
            for (uint32_t c = 9; pieces && c < 700; c += 2) ex_take(c);
            lost = ex_check();
            start(0);
            assert(kz_write_begin(&w, &n) == KZ_WRITTEN);
            for (unsigned i = 0; i < 5; i++) assert(kz_write_file(&w, i + 1, "JPG", data, 5000) == KZ_WRITTEN);
            writes = 0;
            allowed = most;
            bool done = kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "JPG", data + 512, bytes - 512) == KZ_WRITTEN;
            if (!all) {
                allowed = ~0ul;
                assert(!done && kz_write_file(&w, n, "JPG", data + 512, bytes - 512) == KZ_WRITTEN);
                all = writes;
                continue;
            }
            unsigned loose = ex_check() - lost;
            assert(files == (done ? 6 : 5) && ex_holds(0, data) && (!done || ex_holds(5, data + 512)) && loose <= bytes / EX_SIZE + 1);
            cut += !done;
            // The next one is right again, whatever the last one has left.
            allowed = ~0ul;
            assert(kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "DNG", data, 9000) == KZ_WRITTEN);
            assert(ex_check() - lost == loose && files == (done ? 7 : 6));
        }
    // Full, or with a map that is somewhere else.
    ex_format(true);
    memset(ex_cluster(EX_MAP), 0xff, (EX_CLUSTERS + 7) / 8);
    start(0);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "JPG", data, 5000) == KZ_CARD_FULL && !writes);
    set(ex_cluster(EX_ROOT) + 52, 4, EX_CLUSTERS + 2);
    assert(kz_write_begin(&w, &n) == KZ_CARD_LOST && !writes);
    return cut;
}

// Everything goes but what Kaizen starts from, its settings and the card's name. Returns how many cards were pulled out
// meanwhile. `far` is a root of two clusters with these files in the second one, among many others and with long names.
static bool still_there(bool ex, const uint8_t *data, uint32_t bytes)
{
    bool found = false;
    for (unsigned i = 0; i < files && i < 64; i++)
        found |= !strncmp(names[i], ex ? "FM_EXR2.BIN" : "FM_EXR2 BIN", 11) && sizes[i] == bytes && (ex ? ex_holds(i, data) : holds(i, data));
    return found;
}
static unsigned erase_card(bool ex, bool far, const uint8_t *data, uint32_t bytes, unsigned long most, bool *done)
{
    static uint8_t name[12];
    struct kz_settings keep = wish(12), seen = { 0 };
    uint32_t n, second = ex ? 1400 : 60000;
    if (ex) ex_format(true); else format(true, 65000);
    uint8_t *root = ex ? ex_cluster(EX_ROOT) : cluster(2), *to = root + (ex ? 192 : 64);
    if (far) {
        for (unsigned i = 0; to < root + (ex ? EX_SIZE : SPC * 512); i++, to += ex ? 128 : 32) {
            snprintf((char *)name, sizeof name, "OTHER%03uTXT", i);
            if (ex) ex_set(to, "A rather long name.txt", 0x20, 1, 0, 0);
            else {
                memcpy(to, name, 11);
                set(to + 26, 2, 1000 + i);
                set(to + 28, 4, 100);
                link_both(1000 + i, 0x0fffffff);
            }
            if (ex && to + 256 > root + EX_SIZE) {
                to[128] = to[160] = 5;
                break;
            }
        }
        if (ex) ex_take(second), set(ex_link(EX_ROOT), 4, second), set(ex_link(second), 4, 0xffffffff);
        else link_both(2, second), link_both(second, 0x0fffffff);
        to = ex ? ex_cluster(second) : cluster(second);
        if (!ex) {
            memcpy(to, "Af\0m\0_\0e\0x\0\x0f\0", 13);
            to += 32;
        }
    }
    // The file that the camera starts from, in pieces.
    uint32_t size = ex ? EX_SIZE : SPC * 512, first = 300, c = first;
    for (uint32_t at_byte = 0; at_byte < bytes; at_byte += size) {
        bool more = at_byte + size < bytes;
        uint32_t next = c + (at_byte / size % 5 == 4 ? 7 : 1);
        memcpy(ex ? ex_cluster(c) : cluster(c), data + at_byte, more ? size : bytes - at_byte);
        if (ex) ex_take(c), set(ex_link(c), 4, more ? next : 0xffffffff);
        else link_both(c, more ? next : 0x0fffffff);
        c = next;
    }
    if (ex) ex_set(to, "FM_EXR2.BIN", 0x20, 1, first, bytes);
    else {
        memcpy(to, "FM_EXR2 BIN ", 12);
        set(to + 26, 2, first);
        set(to + 28, 4, bytes);
    }
    start(0);
    keep.last = 4321;
    assert(kz_keep(&w, &keep) == KZ_WRITTEN);
    for (unsigned i = 0; i < 8; i++)
        assert(kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "JPG", data + i, 20000) == KZ_WRITTEN);
    // The check for exFAT does not know that the root can have a second cluster.
    assert((ex ? ex_check() == far : !check()) && still_there(ex, data, bytes) && files > 9);
    start(0);
    allowed = most;
    *done = kz_erase(&w) == KZ_WRITTEN;
    unsigned long wrote = writes;
    // In the middle there can be two entries for the same file, when it was not in the first sector. No reader minds.
    if (!far) {
        unsigned loose = ex ? ex_check() : check();
        assert(still_there(ex, data, bytes) && (!*done || (!loose && files == 2)));
    }
    allowed = ~0ul;
    assert(kz_erase(&w) == KZ_WRITTEN);
    assert(!(ex ? ex_check() : check()) && files == 2 && still_there(ex, data, bytes) && w.last == 8);
    assert(kz_recall(&w, &seen) && kz_same_settings(&seen, &keep) && seen.last == 4321);
    if (!ex) assert(used == 1 + 1 + (bytes + size - 1) / size && at(card + (PART + 1) * 512 + 488, 4) == CLUSTERS - used &&
                    !memcmp(cluster(2), "KAIZEN     \x08", 12) && at(link_of(0, 0), 4) == 0x0ffffff8 && at(link_of(1, 1), 4) == 0x0fffffff);
    else assert(ex_cluster(EX_ROOT)[0] == 0x83 && ex_cluster(EX_ROOT)[32] == 0x81 && ex_cluster(EX_ROOT)[64] == 0x82);
    // And photos again, with the numbers going on.
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 9 && w.folder == 100 && kz_write_file(&w, n, "DNG", data, 50000) == KZ_WRITTEN);
    assert(!(ex ? ex_check() : check()) && files == 3 && still_there(ex, data, bytes));
    return (unsigned)wrote;
}
static unsigned erase_test(const uint8_t *data)
{
    unsigned cut = 0;
    for (unsigned kind = 0; kind < 4; kind++) {
        bool done;
        unsigned all = erase_card(kind & 1, kind & 2, data, 125453, ~0ul, &done);
        assert(done);
        for (unsigned most = 0; most < all; most += most < 60 || most + 40 > all ? 1 : 29, cut++) {
            erase_card(kind & 1, kind & 2, data, 125453, most, &done);
            assert(!done);
        }
    }
    // A start file that leads nowhere, or no file system: nothing is touched.
    format(true, 65000);
    memcpy(cluster(2) + 64, "FM_EXR2 BIN ", 12);
    set(cluster(2) + 64 + 26, 2, 700);
    set(cluster(2) + 64 + 28, 4, 9000);
    start(0);
    assert(kz_erase(&w) == KZ_CARD_LOST && !writes);
    memset(card + PART * 512, 0, 512);
    assert(kz_erase(&w) == KZ_CARD_LOST && !writes);
    return cut;
}

// A card of any size, of which only the sectors with something in them are kept.
enum { KEPT = 4096 };
static struct { uint32_t sector; uint8_t data[512]; } kept[KEPT];
static uint32_t kept_count, thin_sectors, thin_fails;
static uint8_t *thin(uint32_t sector)
{
    for (uint32_t i = 0; i < kept_count; i++) if (kept[i].sector == sector) return kept[i].data;
    return 0;
}
static bool thin_read(void *device, uint32_t sector, uint32_t count, uint8_t *to)
{
    (void)device;
    assert(count && count <= thin_sectors && sector <= thin_sectors - count);
    if (thin_fails && !--thin_fails) return false;
    for (; count--; sector++, to += 512) {
        const uint8_t *have = thin(sector);
        if (have) memcpy(to, have, 512); else memset(to, 0, 512);
    }
    return true;
}
static bool thin_write(void *device, uint32_t sector, uint32_t count, const uint8_t *from)
{
    static const uint8_t nothing[512];
    (void)device;
    assert(count && count <= thin_sectors && sector <= thin_sectors - count);
    for (; count--; sector++, from += 512, writes++) {
        if (writes == allowed) return false;
        uint8_t *have = thin(sector);
        bool empty = !memcmp(from, nothing, 512);
        if (!have && !empty) {
            assert(kept_count < KEPT);
            kept[kept_count].sector = sector;
            have = kept[kept_count++].data;
        }
        if (have) memcpy(have, from, 512);
    }
    return true;
}
static bool thin_block(void *device, uint32_t sector, uint8_t *to) { return thin_read(device, sector, 1, to); }

// Another system's partition table and data, and nothing that Kaizen knows.
static void thin_start(uint32_t sectors)
{
    static uint8_t old[KZ_WINDOW * 512];
    memset(old, 0xa5, sizeof old);
    thin_sectors = sectors;
    kept_count = thin_fails = 0;
    allowed = ~0ul;
    thin_write(0, 0, KZ_WINDOW, old);
    thin_write(0, KZ_WINDOW, 2, old);
    for (uint32_t at_sector = 8192; at_sector < 8192 + 1024; at_sector += KZ_WINDOW) thin_write(0, at_sector, KZ_WINDOW, old);
    memset(&w, 0, sizeof w);
    w = (struct kz_writer){ .read = thin_read, .write = thin_write, .sectors = sectors, .last = 41, .date = { 26, 12, 25, 13, 45, 31 } };
    writes = 0;
}
static unsigned format_test(const uint8_t *data)
{
    static const uint32_t sizes[] = { 4300000, 7744512, 31116288, 62333952, 124735488, 1000215216, 4000000000u };
    static struct kz_card review;
    unsigned cut = 0;
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        uint32_t n;
        thin_start(sizes[i]);
        assert(kz_write_begin(&w, &n) == KZ_CARD_LOST && !writes);
        assert(kz_erase(&w) == KZ_WRITTEN);
        unsigned long all = writes;
        // The numbers in the first sector of the partition, as Microsoft's description relates them.
        const uint8_t *table = thin(0), *b = thin(8192), *info = thin(8193);
        uint32_t reserved = at(b + 14, 2), fat = at(b + 36, 4), size = at(b + 32, 4), clusters = (size - reserved - 2 * fat) / 64;
        assert(at(table + 454, 4) == 8192 && at(table + 458, 4) == size && size == sizes[i] - 8192 && table[450] == 12 && at(table + 510, 2) == 0xaa55);
        assert(b[0] == 0xeb && b[2] == 0x90 && at(b + 11, 2) == 512 && b[13] == 64 && b[16] == 2 && !at(b + 17, 4) && b[21] == 0xf8 && !at(b + 22, 2) &&
               at(b + 28, 4) == 8192 && at(b + 44, 4) == 2 && at(b + 48, 2) == 1 && at(b + 50, 2) == 6 && at(b + 510, 2) == 0xaa55);
        assert(reserved >= 32 && !((reserved + 2 * fat) % 8192) && clusters >= 65525 && clusters < 0x0ffffff5 && fat * 128 >= clusters + 2 && fat <= clusters / 128 + 2 + (reserved + 2 * fat) / 8192);
        assert(!memcmp(b, thin(8198), 512) && !memcmp(info, thin(8199), 512) && at(info + 488, 4) == clusters - 1);
        for (unsigned copy = 0; copy < 2; copy++) {
            const uint8_t *links = thin(8192 + reserved + copy * fat);
            assert(at(links, 4) == 0x0ffffff8 && at(links + 4, 4) == 0x0fffffff && at(links + 8, 4) == 0x0fffffff && !at(links + 12, 4));
        }
        unsigned something = 0;
        for (uint32_t k = 0; k < kept_count; k++)
            for (unsigned j = 0; j < 512; j++) if (kept[k].data[j]) { something++; break; }
        assert(something == 7);
        // Photos, their numbers going on, and an empty card again without a new file system.
        assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 42 && kz_write_file(&w, n, "JPG", data, 90000) == KZ_WRITTEN);
        assert(kz_scan(&review, thin_block, 0, sizes[i]) && review.count == 1 && review.files[0].number == 1000042);
        thin(8192)[200] = 1;
        assert(kz_erase(&w) == KZ_WRITTEN && thin(8192)[200] == 1 && kz_scan(&review, thin_block, 0, sizes[i]) && !review.count);
        if (i > 1) continue;
        // Pulled out at any moment there is none, and the next attempt makes one.
        for (unsigned long most = 0; most < all; most += most < 80 || most + 40 > all ? 1 : 197, cut++) {
            struct kz_volume v;
            uint8_t block[512];
            thin_start(sizes[i]);
            allowed = most;
            assert(kz_erase(&w) == KZ_CARD_LOST && !kz_mount(&v, thin_block, 0, sizes[i], block));
            allowed = ~0ul;
            assert(kz_erase(&w) == KZ_WRITTEN && kz_scan(&review, thin_block, 0, sizes[i]));
        }
        // If the card does not give a sector, nobody knows whether it has one, and nothing happens. The first erasing reads two for that.
        for (unsigned nth = 1; nth < 3; nth++) {
            writes = 0;
            thin_fails = nth;
            assert(kz_erase(&w) == KZ_CARD_LOST && !writes);
        }
        thin_fails = 0;
    }
    thin_start(4000000);
    assert(kz_erase(&w) == KZ_CARD_LOST && !writes);    // too small for FAT32
    return cut;
}

int test_write(void)
{
    enum { BYTES = 300000 };
    static uint8_t data[(BYTES / 512 + 1) * 512];
    uint32_t n;
    uint8_t date[6] = { 27, 12, 31, 23, 59, 58 };
    char text[20] = "";
    kz_date_add(date, 1);
    kz_date_add(date, 1 + 59 * 86400);
    kz_date_text(text, date);
    assert(!strcmp(text, "2028:02:29 00:00:00"));
    kz_date_add(date, 86400 + 3725);
    kz_date_text(text, date);
    assert(!strcmp(text, "2028:03:01 01:02:05"));
    card = malloc((size_t)SECTORS * 512);
    assert(card);
    for (unsigned i = 0; i < BYTES; i++) data[i] = (uint8_t)(i * 2654435761u >> 24);

    for (unsigned i = 0; i < 4; i++) queue_test(data, i & 1, i & 2);
    puts("PASS  Pending photos on FAT32 and exFAT, interrupted writes, recovery and retirement (host)");

    // An empty card gets its folders. The number goes on from the last card's.
    format(false, 65000);
    start(41);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 42 && w.folder == 100);
    assert(kz_write_file(&w, n, "JPG", data, BYTES) == KZ_WRITTEN);
    assert(kz_write_file(&w, n, "DNG", data + 512, BYTES - 700) == KZ_WRITTEN);
    assert(!check() && files == 2 && !strcmp(names[0], "DSCF0042JPG") && !strcmp(names[1], "DSCF0042DNG"));
    assert(holds(0, data) && holds(1, data + 512) && sizes[0] == BYTES);
    assert(at(card + (PART + 1) * 512 + 488, 4) == 65000 - (used - 1));
    const uint8_t *entry = cluster(at(cluster(at(cluster(2) + 32 + 26, 2)) + 64 + 26, 2)) + 64;
    assert(!memcmp(entry, "DSCF0042JPG ", 12) && at(entry + 24, 2) == (46 << 9 | 12 << 5 | 25) &&
           at(entry + 22, 2) == (13 << 11 | 45 << 5 | 15));

    // The highest of Fuji's folders, and what is higher: the card's last number or the camera's.
    format(true, 0xffffffff);
    memcpy(cluster(4), "DSCF0007RAF ", 12);
    cluster(4)[26] = 6;
    set(cluster(4) + 28, 4, 100);
    link_both(6, 0x0fffffff);
    start(3);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 8 && w.folder == 103);
    // Data in pieces, where there is room. Two clusters at the end are the last ones.
    for (uint32_t c = 7; c < 66000; c += c % 3 ? 2 : 1) link_both(c, 0x0fffffff);
    w.from = 65900;
    unsigned lost = check();
    assert(kz_write_file(&w, n, "JPG", data, BYTES) == KZ_WRITTEN && check() == lost && files == 2 && holds(1, data));
    assert(at(card + (PART + 1) * 512 + 488, 4) == 0xffffffff);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 9);

    // More photos than a cluster of the folder can name, then a new folder after 9999.
    format(true, 0xffffffff);
    start(9900);
    for (unsigned i = 9901; i <= 9999; i++) {
        assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == i && w.folder == 103);
        assert(kz_write_file(&w, n, "JPG", data, 5000) == KZ_WRITTEN);
    }
    assert(!check() && files == 99);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 1 && w.folder == 104);
    assert(kz_write_file(&w, n, "JPG", data, 5000) == KZ_WRITTEN && !check() && files == 100);

    // A foreign 999 folder need not prevent the next file in an existing Fuji folder.
    memcpy(cluster(3) + 32, "999CANON   ", 11);
    start(1);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && n == 2 && w.folder == 104);
    assert(kz_write_file(&w, n, "JPG", data, 5000) == KZ_WRITTEN && !check() && files == 101);

    // The mosaic alone would fit, but it would leave no room to finish.
    format(true, 0xffffffff);
    for (uint32_t c = 6; c < CLUSTERS + 2 - 10; c++) link_both(c, 0x0fffffff);
    start(0);
    assert(!kz_stage_begin(&w, &n, 8192));
    assert(kz_write_file(&w, n, "KZQ", data, 16384) == KZ_CARD_FULL && !writes);
    assert(!kz_write_begin(&w, &n) && !kz_write_file(&w, n, "JPG", data, 8192));

    // A full card takes nothing and stays as it was.
    format(true, 0xffffffff);
    for (uint32_t c = 6; c < CLUSTERS + 2 - 100; c++) link_both(c, 0x0fffffff);
    start(0);
    assert(kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "DNG", data, BYTES) == KZ_CARD_FULL && !writes);
    assert(kz_write_file(&w, n, "JPG", data, 100 * SPC * 512) == KZ_WRITTEN && check() == CLUSTERS + 2 - 106 && files == 1);

    // Pulled out after any number of sectors: what was there stays, and a new name is a whole photo.
    unsigned long all = 0;
    unsigned cut = 0;
    for (unsigned long most = 0; !all || most <= all; most += most < 60 || most + 60 > all ? 1 : 97) {
        format(true, 65000);
        start(0);
        assert(kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "JPG", data, 40000) == KZ_WRITTEN);
        writes = 0;
        allowed = most;
        bool done = kz_write_begin(&w, &n) == KZ_WRITTEN && kz_write_file(&w, n, "JPG", data + 512, BYTES - 512) == KZ_WRITTEN;
        if (!all) {
            allowed = ~0ul;                             // the first round tells how many there are
            assert(!done && kz_write_file(&w, n, "JPG", data + 512, BYTES - 512) == KZ_WRITTEN);
            all = writes;
            continue;
        }
        unsigned loose = check();
        assert(files == (done ? 2 : 1) && holds(0, data) && (!done || holds(1, data + 512)) && loose <= BYTES / SPC / 512 + 1);
        cut += !done;
    }
    cut += settings();
    unsigned ex = ex_test(data, BYTES), erased = erase_test(data), prepared = format_test(data);
    // A FAT that leads nowhere is not followed.
    format(true, 0xffffffff);
    link_both(3, 3);
    memset(cluster(3) + 64, 0xe5, SPC * 512 - 64);
    start(0);
    assert(kz_write_begin(&w, &n) == KZ_CARD_LOST && !writes);
    free(card);
    printf("PASS  Card writer: folders, numbers, pieces, settings, a full card, and %u cards pulled out while writing (host)\n"
           "PASS  exFAT: the same, folders that are full, Review, and %u cards pulled out (host)\n"
           "PASS  Erasing a card but for what Kaizen starts from, and %u cards pulled out meanwhile (host)\n"
           "PASS  A file system for a card that has none, 2 GB to 2 TB, and %u cards pulled out (host)\n", cut, ex, erased, prepared);
    return 0;
}
