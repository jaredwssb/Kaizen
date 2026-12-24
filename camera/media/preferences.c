#include "preferences.h"

static bool good(uint32_t record)
{
    return ((record ^ (record >> 16)) & 0xffffu) == 0xffffu &&
           (record & 0xe0u) == 0xa0u && (record & 3) < 3 && ((record >> 2) & 7) < 5;
}

static unsigned newest(const struct kz_store *s)
{
    if (!good(s->slot[1])) return 0;
    if (!good(s->slot[0])) return 1;
    uint8_t delta = (uint8_t)((s->slot[1] >> 8) - (s->slot[0] >> 8));
    return delta && delta < 128;
}

bool kz_restore(const struct kz_store *s, struct kz_preferences *p)
{
    uint32_t record = s->slot[newest(s)];
    if (!good(record)) return false;
    p->files = record & 3;
    p->brightness = (int)((record >> 2) & 7) - 2;
    return true;
}

unsigned kz_save(struct kz_store *s, struct kz_preferences p)
{
    unsigned old = newest(s);
    unsigned gen = good(s->slot[old]) ? ((s->slot[old] >> 8) + 1) & 255 : 0;
    uint32_t word = (gen << 8) | 0xa0u | ((unsigned)(p.brightness + 2) << 2) | p.files;
    s->slot[old ^ 1] = word | (~word << 16);
    return old ^ 1;
}
