#include "media/card.h"
#include "media/preferences.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { DATA = 601, SECTORS = 70000 };
static uint8_t boot[512], fat[512], blocks[7][512];
static unsigned calls;

static bool sector(void *device, uint32_t lba, uint8_t *out)
{
    (void)device;
    assert(lba < SECTORS);
    calls++;
    if (lba == 0) memcpy(out, boot, 512);
    else if (lba == 1) memcpy(out, fat, 512);
    else if (lba >= DATA && lba < DATA + 7) memcpy(out, blocks[lba - DATA], 512);
    else return false;
    return true;
}

static void put(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(value >> (8*i));
}

static void entry(uint8_t *e, const char name[12], unsigned first, unsigned size)
{
    memcpy(e, name, 11);
    e[11] = size ? 32 : 16;
    e[26] = (uint8_t)first;
    put(e + 28, size);
}

// A card where each byte tells its place, and only the FAT means anything.
enum { FAT_AT = 8, DATA_AT = 40, CLUSTER = 4 };
static uint32_t chain[128];
static unsigned runs, failing;
static uint8_t content(uint32_t lba, unsigned i) { return (uint8_t)(lba * 7 + i + i / 256 * 3); }
static bool plain(void *device, uint32_t lba, uint8_t *out)
{
    (void)device;
    for (unsigned i = 0; i < 512; i++) out[i] = lba == FAT_AT ? (uint8_t)(chain[i / 4] >> 8 * (i % 4)) : content(lba, i);
    return true;
}
static bool run(void *device, uint32_t lba, uint32_t count, uint8_t *out)
{
    if (++runs == failing) return false;
    while (count--) {
        assert(plain(device, lba++, out));
        out += 512;
    }
    return true;
}

static void loading(void)
{
    static struct kz_card c;
    static uint8_t memory[512 + 24 * 512 + 1];
    static const uint32_t order[6] = {10, 11, 12, 20, 21, 5};
    for (unsigned i = 0; i < 5; i++) chain[order[i]] = order[i + 1];
    chain[5] = 0x0fffffff;
    c = (struct kz_card){ .read = plain, .fat = FAT_AT, .data = DATA_AT, .last = 127, .per_cluster = CLUSTER, .count = 1 };
    struct kz_stream s;
    // Every length around the ends of sectors and clusters, from the start and from inside the file.
    for (unsigned size = 1; size <= 24 * 512; size += size % 512 < 3 || size % 512 > 508 ? 1 : 101)
        for (unsigned skip = 0; skip < size && skip < 2300; skip = skip * 2 + 148) {
            c.files[0] = (struct kz_file){1, 10, size, KZ_JPG, 0};
            assert(kz_open(&s, &c, 0) && kz_read(&s, NULL, skip) == skip);
            memset(memory, 0xa5, sizeof memory);
            runs = 0;
            uint8_t *from = kz_load(&s, memory + 512, 24 * 512, run);
            assert(from && from <= memory + 512 && from >= memory && runs <= 3 && !s.remaining);
            assert((unsigned)(memory + 512 - from) % 512 == (skip % 512 ? (size - skip < 512 - skip % 512 ? size - skip : 512 - skip % 512) : 0));
            for (unsigned i = skip; i < size; i++)
                assert(from[i - skip] == content(DATA_AT + (order[i / 2048] - 2) * CLUSTER + i / 512 % 4, i % 512));
            assert(memory[sizeof memory - 1] == 0xa5);
        }
    c.files[0].size = 24 * 512;
    assert(kz_open(&s, &c, 0) && !kz_load(&s, memory + 512, 24 * 512 - 1, run));   // no room
    for (failing = 1; failing <= 3; failing++) {
        runs = 0;
        assert(kz_open(&s, &c, 0) && !kz_load(&s, memory + 512, 24 * 512, run));
    }
    failing = 0;
    c.files[0].size++;                                  // longer than its chain
    assert(kz_open(&s, &c, 0) && !kz_load(&s, memory, 25 * 512, run));
    c.files[0] = (struct kz_file){1, 10, 600, KZ_JPG, memory};
    assert(kz_open(&s, &c, 0) && !kz_load(&s, memory + 512, 24 * 512, run));        // that is in memory already
}

int test_media(void)
{
    struct kz_store store = {{0, 0}};
    struct kz_preferences restored = {0};
    assert(!kz_restore(&store, &restored));
    for (int i = 0; i < 520; i++) {
        struct kz_preferences p = {i % 3, i % 5 - 2};
        unsigned slot = kz_save(&store, p);
        assert(kz_restore(&store, &restored));
        assert(restored.files == p.files && restored.brightness == p.brightness);
        if (i) {
            struct kz_store broken = store;
            broken.slot[slot] ^= 0x8000u;
            assert(kz_restore(&broken, &restored));
            assert(restored.files == (i-1) % 3 && restored.brightness == (i-1) % 5 - 2);
        }
    }
    boot[12] = 2;
    boot[13] = boot[14] = boot[16] = 1;
    boot[510] = 0x55;
    boot[511] = 0xaa;
    put(boot + 32, SECTORS);
    put(boot + 36, 600);
    put(boot + 44, 2);
    entry(blocks[0], "DCIM       ", 3, 0);
    entry(blocks[1], "100_FUJI   ", 4, 0);
    entry(blocks[2], "DSCF0001JPG", 5, 520);
    entry(blocks[2] + 32, "DSCF0002JPG", 6, 4);
    entry(blocks[2] + 64, "DSCF0001RAF", 7, 1000);
    entry(blocks[2] + 96, "DSCF0003RAF", 7, 1000);
    entry(blocks[2] + 128, "DSCF0003JPG", 6, 4);
    entry(blocks[2] + 160, "DSCF0004RAF", 7, 1000);
    put(fat + 5 * 4, 8); // Noncontiguous second cluster.
    memset(blocks[3], 1, 512);
    memset(blocks[6], 2, 512);
    struct kz_card c;
    assert(kz_scan(&c, sector, NULL, SECTORS));
    assert(c.count == 4 && c.files[0].number == 1000004 && c.files[0].kind == KZ_RAF);
    assert(c.files[1].kind == KZ_JPG && c.files[1].first == 6);
    assert(c.files[3].kind == KZ_JPG && c.files[3].first == 5);
    struct kz_stream stream;
    uint8_t data[32];
    assert(!kz_open(&stream, &c, 4));
    assert(kz_open(&stream, &c, 3));
    assert(kz_read(&stream, NULL, 508) == 508);
    assert(kz_read(&stream, data, 32) == 12 && data[3] == 1 && data[4] == 2 && data[11] == 2);
    assert(!kz_read(&stream, data, 1));
    // Skipping ends where reading does, on every side of the cluster's end.
    for (unsigned n = 0; n <= 520; n++) {
        assert(kz_open(&stream, &c, 3) && kz_read(&stream, NULL, n / 3) == n / 3);
        assert(kz_skip(&stream, n - n / 3) && stream.remaining == 520 - n);
        assert(kz_read(&stream, data, 1) == (n < 520) && (n == 520 || data[0] == (n < 512 ? 1 : 2)));
    }
    assert(kz_open(&stream, &c, 3) && !kz_skip(&stream, 521) && stream.remaining == 520);
    put(fat + 5 * 4, 0x0ffffff7);
    assert(kz_scan(&c, sector, NULL, SECTORS));         // the last part of the FAT is remembered until then
    assert(kz_open(&stream, &c, 3) && !kz_skip(&stream, 513));
    assert(kz_open(&stream, &c, 3) && kz_read(&stream, NULL, 520) == 512);
    assert(!kz_scan(&c, sector, NULL, SECTORS - 1) && !c.count);
    put(boot + 36, UINT32_MAX);
    assert(!kz_scan(&c, sector, NULL, SECTORS));
    put(boot + 36, 600);
    memset(blocks[0], 0xe5, 512);
    put(fat + 2 * 4, 2);
    calls = 0;
    assert(!kz_scan(&c, sector, NULL, SECTORS) && !c.count && calls <= 8193);
    loading();
    puts("PASS  Fragmented FAT32, malformed chains and preference rollover (host)");
    return 0;
}
