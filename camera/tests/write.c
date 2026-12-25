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
    return (struct kz_settings){ { (uint8_t)(i % 7), (uint8_t)(i / 7 % 7), (uint8_t)(i % 3) }, { (uint8_t)((i + 1) % 3), (int8_t)(i % 5) - 2 } };
}

// What Kaizen remembers, next to photos. Returns how many cards were pulled out.
static unsigned settings(void)
{
    static uint8_t before[SPC * 512], photo[512 * 9];
    struct kz_settings s = wish(4), seen;
    uint32_t n;
    unsigned cut = 0;
    format(false, 65000);
    start(0);
    assert(!kz_recall(&w, &s) && kz_same_settings(&s, &(struct kz_settings){ { 4, 0, 1 }, { 2, 2 } }) && !writes);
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
    // A FAT that leads nowhere is not followed.
    format(true, 0xffffffff);
    link_both(3, 3);
    memset(cluster(3) + 64, 0xe5, SPC * 512 - 64);
    start(0);
    assert(kz_write_begin(&w, &n) == KZ_CARD_LOST && !writes);
    free(card);
    printf("PASS  Card writer: folders, numbers, pieces, settings, a full card, and %u cards pulled out while writing (host)\n", cut);
    return 0;
}
