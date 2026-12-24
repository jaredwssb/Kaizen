#ifndef KZ_TAGS_H
#define KZ_TAGS_H
#include <stdint.h>

// Little-endian TIFF directories, for DNG and Exif.
enum { TAG_BYTE = 1, TAG_ASCII, TAG_SHORT, TAG_LONG, TAG_RATIONAL, TAG_BYTES = 7, TAG_SRATIONAL = 10 };
struct tag { uint16_t id, type; uint32_t count, value; };

static inline void tag_short(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void tag_long(uint8_t *p, uint32_t v)
{
    tag_short(p, v);
    tag_short(p + 2, v >> 16);
}
static inline uint32_t tag_get(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline void tag_text(uint8_t *p, const char *s)
{
    do *p++ = (uint8_t)*s;
    while (*s++);
}
static inline void tag_list(uint8_t *p, const struct tag *t, unsigned n)
{
    tag_short(p, n);
    for (p += 2; n--; p += 12, t++) {
        tag_short(p, t->id);
        tag_short(p + 2, t->type);
        tag_long(p + 4, t->count);
        tag_long(p + 8, t->value);
    }
}
#endif
