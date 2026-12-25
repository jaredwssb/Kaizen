#ifndef KAIZEN_XE2_LENS_H
#define KAIZEN_XE2_LENS_H
// What the camera and a lens with contacts say to each other, and what the lens tells of itself.
// A message is four bytes: 16 bits of content, one that says it only confirms, 9 for what it is
// about, and 5 for a check. Both sides send at the same time, first a message or zeros and
// then what confirms the other's. So the answer comes with the camera's next message.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum lens_about {
    LENS_RECORD = 0x14, LENS_CAMERA = 0x18, LENS_STATUS = 0x20, LENS_FOCUS_AT, LENS_IRIS_AT, LENS_ZOOM_AT = 0x24,
    LENS_RING = 0x30, LENS_FOCUS_STEPS = 0x32, LENS_LEAVES = 0x40, LENS_FOCUS_SPEED = 0x54, LENS_FOCUS_HOW, LENS_FOCUS_TO, LENS_FOCUS_STOP = 0x58,
    LENS_IRIS_HOW = 0x61, LENS_IRIS_TO, LENS_MORE = 0x96, LENS_MOTOR = 0xa0, LENS_DATA = 0xc0, LENS_CALM = 0xff,
};
enum { LENS_CONFIRMS = 1 << 15, LENS_NO_MOTOR = 0x8001, LENS_FOCUS_MOTOR = 0x8002, LENS_IRIS_MOTOR = 0x8004,
       LENS_SCANS = 0x1000, LENS_GOES = 0x1003, LENS_PARKS = 0x1103, LENS_BY_HAND = 0x9100,       // LENS_FOCUS_HOW
       LENS_FASTEST = 0x7fff,
       LENS_BLOCK = 2048, LENS_BLOCKS_MOST = 60, LENS_CODES = 31 };

static inline uint32_t lens_check(uint32_t word)
{
    uint32_t sum = word >> 6 & 1;
    for (unsigned at = 7; at < 32; at += 5) sum += word >> at & 31;
    return sum & 31;
}
static inline uint32_t lens_word(unsigned about, unsigned content, bool confirms)
{
    uint32_t word = (uint32_t)content << 16 | (confirms ? LENS_CONFIRMS : 0) | (about & 0x1ff) << 6;
    return word | lens_check(word) << 1;
}
static inline bool lens_valid(uint32_t word) { return (word >> 1 & 31) == lens_check(word) && !(word & 1); }
static inline unsigned lens_about(uint32_t word) { return word >> 6 & 0x1ff; }

// What the camera's confirmation says: how many messages it had sent before this one, unless it sent
// none, and whether there was one to confirm.
static inline uint32_t lens_confirm(uint32_t sent, unsigned count, uint32_t heard)
{
    return lens_word(heard ? lens_about(heard) : 0, 0x800 | (sent ? (count & 7) << 8 : 0) | (heard ? 0 : 0x10), true);
}

// What the lens says about its focus ring in LENS_STATUS. One from before 1.10 has the ring's speed
// there, 1 to 4 in either direction. A later one counts steps, and tells them when asked.
enum { LENS_FOCUS_TURNED = 1 << 3, LENS_RING_TURNED = 1 << 4, LENS_ZOOMED = 1 << 5 };
static inline int lens_ring_speed(unsigned status)
{
    int speed = (int)(status >> 8 & 3) + 1;
    return !(status & LENS_FOCUS_TURNED) ? 0 : status & 1 << 10 ? speed : -speed;
}

// From its record of 128 bytes.
static inline bool lens_counts(const volatile uint8_t *record) { return (record[0x62] << 8 | record[0x63]) >= 0x110; }

// From its data, for one place of its zoom. Focus goes from `infinity` to `near`, which is more. An
// aperture is the number of thirds of a stop from the widest that the lens has, and f[] has
// 100 times its F-number. Focal lengths are in 0.1 mm.
struct lens {
    char name[33];
    uint8_t zooms, first, last;         // places of the zoom, and the apertures at this one
    int infinity, near, scan;           // units, and units a second while the camera looks for the focus
    uint16_t focal, shortest, longest, bright[2], f[LENS_CODES];
};

static inline unsigned lens_16(const volatile uint8_t *at) { return at[0] | (unsigned)at[1] << 8; }
static inline unsigned lens_f(const volatile uint8_t *table, unsigned zoom, unsigned aperture)
{
    unsigned index = table[0x12600 + LENS_CODES * zoom + aperture];
    return index < LENS_CODES ? lens_16(table + 0x530 + 2 * index) : 0;
}

// False if it cannot be right.
static inline bool lens_read(const volatile uint8_t *data, unsigned blocks, unsigned zoom, struct lens *l)
{
    const volatile uint8_t *own = data + (blocks - 4) * LENS_BLOCK, *table = data;
    if (blocks < 43 || blocks > LENS_BLOCKS_MOST || own[0x47] != 0x55 || own[0x48] != 0xaa) return false;
    unsigned zooms = own[0xf80], codes = own[0xf82], end = zooms - 1;
    if (!zooms || zooms > 100 || !codes || codes > LENS_CODES) return false;
    if (zoom > end) zoom = end;
    *l = (struct lens){ .zooms = (uint8_t)zooms, .first = table[0x2c8 + zoom], .last = table[0x32d + zoom] };
    for (unsigned i = 0; i < sizeof l->name - 1; i++) {
        uint8_t c = own[0x4a + i];
        if (c < ' ' || c > '~') break;
        l->name[i] = (char)c;
    }
    l->infinity = (int16_t)lens_16(own + 0x317 + 2 * zoom);
    l->near = l->infinity + (int)lens_16(own + 0x572 + 2 * zoom);
    l->scan = (int)lens_16(own + 0x1674 + 2 * zoom);
    l->focal = (uint16_t)lens_16(table + 0x134 + 2 * zoom);
    l->shortest = (uint16_t)lens_16(table + 0x134);
    l->longest = (uint16_t)lens_16(table + 0x134 + 2 * end);
    l->bright[0] = (uint16_t)lens_f(table, 0, table[0x2c8]);
    l->bright[1] = (uint16_t)lens_f(table, end, table[0x2c8 + end]);
    if (l->first > l->last || l->last >= codes || l->near <= l->infinity || l->near > 0x7fff || !l->focal) return false;
    for (unsigned i = l->first; i <= l->last; i++) {
        unsigned f = lens_f(table, zoom, i);
        if (f < 50 || f > 9900) return false;
        l->f[i] = (uint16_t)f;
    }
    return true;
}
#endif
