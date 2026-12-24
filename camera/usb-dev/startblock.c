/* Check or rewrite internal-flash block 2, the first block of X-E2 4.11 start-up code.
 * Only two places in the block ever change: the start address word at 0x20 and
 * the unused space at 0x100 that holds the automatic SD boot code.
 * The readback here is raw, without error correction; confirm with flashsum.c.
 * Everything is checked before the erase. The new contents stay in RAM and are
 * written again if a write fails. */
typedef unsigned int u32;
typedef unsigned char u8;

enum { BLOCK = 2, PAGES = 64, BYTES = 0x20000, WORD_AT = 0x20, CODE_AT = 0x100, CODE_ROOM = 0x1000 };
enum { MAGIC = 0x4b5a5342, WRITE = 0x57524954 };
enum { OK, BAD_REQUEST, NO_MEMORY, NO_DRIVER, WRONG_SHAPE, BAD_BLOCK, READ_FAILED, BLOCK3_UNKNOWN,
       BLOCK2_UNKNOWN, NEW_MISMATCH, WRITE_FAILED };

struct job {
    u32 magic, action;              /* WRITE writes; anything else only checks */
    u32 before, after, block3;      /* CRC-32 of block 2 now and wanted, and of block 3 */
    u32 word, code_bytes;           /* new start address; bytes of code[], the rest is erased space */
    u32 result, found, found3, erased, tries, erase_status, write_status, bad, readback, driver_started;
    u8 code[];
};

#define CALL(at, type) ((type)(at))
#define malloc CALL(0xbf9994, void *(*)(u32))
#define free CALL(0xbf99b4, void (*)(void *))
#define cache_clean CALL(0x4263c, void (*)(u32))
#define driver_up CALL(0x9c7310, int (*)(void))
#define driver_start CALL(0x9c7404, int (*)(int *))
#define driver_stop CALL(0x9c7504, void (*)(void))
#define block_count CALL(0x9c7330, u32 (*)(void))
#define pages_per_block CALL(0x9c7374, u32 (*)(void))
#define page_size CALL(0x9c73bc, u32 (*)(void))
#define read_marks CALL(0x9bde20, int (*)(u32, u32 *, int, int))
#define classify CALL(0x9c754c, int (*)(const u32 *))
#define read_blocks CALL(0x9c7228, int (*)(u32 *))
#define erase CALL(0x9bd148, int (*)(u32, int, int))
#define write_blocks CALL(0x9c7e58, int (*)(const u32 *, int *))
#define lock CALL(0x9c72e4, void (*)(void))
#define unlock CALL(0x9c72fc, void (*)(void))

static u32 crc(const u8 *p, u32 n)
{
    u32 c = ~0u, bit;
    while (n--) {
        c ^= *p++;
        for (bit = 0; bit < 8; bit++)
            c = (c >> 1) ^ (0xedb88320u & -(c & 1));
    }
    return ~c;
}

static int load(u32 block, u8 *to)
{
    volatile u8 *v = to;
    u32 i, request[6] = { block, 1, (u32)to, 0, 1, 0 };
    for (i = 0; i < BYTES; i++)     /* an old copy must never pass for a fresh read */
        v[i] = 0xa5;
    cache_clean(0);
    return read_blocks(request);
}

static u32 run(struct job *j, u8 *now, u8 *want)
{
    u32 i, marks[4];
    if (pages_per_block() != PAGES || page_size() * PAGES != BYTES || block_count() != 1024)
        return WRONG_SHAPE;
    for (i = 0; i <= BLOCK + 1; i++)    /* a bad block here would shift the start-up code */
        if (read_marks(i * PAGES, marks, 1, 0) != 0 || classify(marks) == 2)
            return BAD_BLOCK;
    if (load(BLOCK + 1, now) != 0)
        return READ_FAILED;
    if ((j->found3 = crc(now, BYTES)) != j->block3)
        return BLOCK3_UNKNOWN;
    if (load(BLOCK, now) != 0)
        return READ_FAILED;
    j->found = crc(now, BYTES);
    if (j->found == j->after)
        return OK;
    if (j->found != j->before)
        return BLOCK2_UNKNOWN;
    for (i = 0; i < BYTES; i++)
        want[i] = now[i];
    for (i = 0; i < 4; i++)
        want[WORD_AT + i] = (u8)(j->word >> (8 * i));
    for (i = 0; i < CODE_ROOM; i++)
        want[CODE_AT + i] = i < j->code_bytes ? j->code[i] : 0xff;
    if (crc(want, BYTES) != j->after)
        return NEW_MISMATCH;
    if (j->action != WRITE)
        return OK;
    for (j->tries = 1; j->tries <= 3; j->tries++) {
        u32 request[7] = { BLOCK, 1, 0, (u32)want, 1, 1, 0 };
        int bad = 0;
        cache_clean(0);
        lock();
        j->erased = 1;
        j->erase_status = (u32)erase(BLOCK * PAGES, 1, 0);
        unlock();
        j->write_status = (u32)write_blocks(request, &bad);
        j->bad = (u32)bad;
        j->readback = load(BLOCK, now) == 0 ? crc(now, BYTES) : 0;
        if (j->readback == j->after)
            return OK;
    }
    return WRITE_FAILED;
}

unsigned char kaizen_main(struct job *j)
{
    int start[2] = { 1, 2000 };
    u8 *raw;
    if (j->magic != MAGIC || j->code_bytes > CODE_ROOM) {
        j->result = BAD_REQUEST;
        return 0;
    }
    raw = malloc(2 * BYTES + 64);
    if (!raw) {
        j->result = NO_MEMORY;
        return 0;
    }
    if (driver_up() != 1) {
        j->driver_started = 1;
        if (driver_start(start) != 0) {
            free(raw);
            j->result = NO_DRIVER;
            return 0;
        }
    }
    {
        u8 *buffer = (u8 *)(((u32)raw + 63) & ~63u);    /* stock uses DMA only when aligned */
        j->result = run(j, buffer, buffer + BYTES);
    }
    if (j->driver_started)
        driver_stop();
    free(raw);
    return 0;
}
