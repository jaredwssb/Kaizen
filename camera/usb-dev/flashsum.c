/* Read-only: CRC-32 of internal-flash blocks, read with error correction as the boot ROM
 * and the backup tool read them (X-E2 4.11). Fuji's block-level read returns raw bits, so
 * this calls the page-level routine. Page status: 0 good, 10 could not be corrected. */
typedef unsigned int u32;
typedef unsigned char u8;
enum { BYTES = 0x20000, PAGES = 64 };
struct job { u32 first, count, result; struct { u32 bad_pages, first_bad, crc; } block[]; };

#define CALL(at, type) ((type)(at))
#define read_pages CALL(0x9bd7cc, u32 (*)(u32, u32, u32, int, int, int, void *, int *))

unsigned char kaizen_main(struct job *j)
{
    u32 table[256], i, n, c;
    int start[2] = { 1, 2000 }, started = 0;
    u8 *raw = CALL(0xbf9994, void *(*)(u32))(BYTES + 64), *p;
    j->result = 1;
    if (!raw)
        return 0;
    if (CALL(0x9c7310, int (*)(void))() != 1) {
        started = 1;
        if (CALL(0x9c7404, int (*)(int *))(start) != 0) {
            CALL(0xbf99b4, void (*)(void *))(raw);
            j->result = 2;
            return 0;
        }
    }
    p = (u8 *)(((u32)raw + 63) & ~63u);
    for (i = 0; i < 256; i++) {
        for (c = i, n = 0; n < 8; n++)
            c = (c >> 1) ^ (0xedb88320u & -(c & 1));
        table[i] = c;
    }
    for (n = 0; n < j->count; n++) {
        for (i = 0; i < BYTES / 4; i++)
            ((volatile u32 *)p)[i] = 0xa5a5a5a5;
        CALL(0x4263c, void (*)(u32))(0);
        j->block[n].bad_pages = j->block[n].first_bad = 0;
        CALL(0x9c72e4, void (*)(void))();
        for (i = 0; i < PAGES; i++) {
            int done = 0;
            u32 status = read_pages((j->first + n) * PAGES + i, 1, (u32)p + i * 2048, 0, 1, 2000, 0, &done);
            if (status && !j->block[n].bad_pages++)
                j->block[n].first_bad = status << 16 | i;
        }
        CALL(0x9c72fc, void (*)(void))();
        for (c = ~0u, i = 0; i < BYTES; i++)
            c = (c >> 8) ^ table[(c ^ p[i]) & 255];
        j->block[n].crc = ~c;
    }
    if (started)
        CALL(0x9c7504, void (*)(void))();
    CALL(0xbf99b4, void (*)(void *))(raw);
    j->result = 0;
    return 0;
}
