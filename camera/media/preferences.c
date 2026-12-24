#include "preferences.h"

static bool good(uint32_t record)
{
    return ((record ^ (record >> 16)) & 0xffffu) == 0xffffu && (record & 0x80u) && (record & 0x7fu) < 3 * 5 * 5;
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
    unsigned all = record & 0x7fu;
    p->files = all % 3;
    p->brightness = (int8_t)((int)(all / 3 % 5) - 2);
    p->auto_iso = all / 15;
    return true;
}

unsigned kz_save(struct kz_store *s, struct kz_preferences p)
{
    unsigned old = newest(s);
    unsigned gen = good(s->slot[old]) ? ((s->slot[old] >> 8) + 1) & 255 : 0;
    uint32_t word = gen << 8 | 0x80u | (((unsigned)p.auto_iso * 5 + (unsigned)(p.brightness + 2)) * 3 + p.files);
    s->slot[old ^ 1] = word | (~word << 16);
    return old ^ 1;
}
