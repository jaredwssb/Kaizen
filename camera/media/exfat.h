#ifndef KZ_EXFAT_H
#define KZ_EXFAT_H
#include <stdbool.h>
#include <stdint.h>

// SDXC cards have exFAT. A file there has three or more entries of 32 bytes in a row: its dates and
// attributes, where it is, and its name in UTF-16. Kaizen only needs names such as DSCF0001.JPG, so
// both ways go through the one entry that FAT32 has for such a file.
enum { KZ_EX_ENTRIES = 3, KZ_EX_SET = 96, KZ_EX_FILE = 0x85, KZ_EX_PLACE = 0xc0, KZ_EX_NAME = 0xc1, KZ_EX_BITMAP = 0x81,
       KZ_EX_UNUSED = 5 };
struct kz_ex_set {
    uint8_t entry[32];              // as on FAT32. A folder that needs the FAT has the size 0
    bool straight;                  // its clusters follow each other, and the FAT says nothing about them
    bool fits;
    uint8_t left, length;
    uint16_t sum, wanted;
};

static inline uint16_t kz_ex_sum(uint16_t sum, uint8_t byte)
{
    return (uint16_t)((uint16_t)(sum << 15 | sum >> 1) + byte);
}

// The next entry of a folder. True when a file or folder is complete that can have such a name.
static inline bool kz_ex_take(struct kz_ex_set *s, const uint8_t *e)
{
    if (e[0] == KZ_EX_FILE) {
        for (unsigned i = 0; i < 32; i++) s->entry[i] = i < 11 ? ' ' : 0;
        s->entry[11] = e[4] & 0x37;
        s->wanted = (uint16_t)(e[2] | e[3] << 8);
        s->sum = 0;
        for (unsigned i = 0; i < 32; i++)
            if (i < 2 || i > 3) s->sum = kz_ex_sum(s->sum, e[i]);
        s->left = e[1];
        s->length = 0;
        s->fits = e[1] >= 2;
        return false;
    }
    if (!s->left || !(e[0] & 0x40)) {
        s->left = 0;
        return false;
    }
    for (unsigned i = 0; i < 32; i++) s->sum = kz_ex_sum(s->sum, e[i]);
    if (e[0] == KZ_EX_PLACE) {
        s->length = e[3];
        s->straight = e[1] & 2;
        s->fits &= e[3] <= 12 && !(e[28] | e[29] | e[30] | e[31]);
        s->entry[20] = e[22];
        s->entry[21] = e[23];
        s->entry[26] = e[20];
        s->entry[27] = e[21];
        for (unsigned i = 0; i < 4 && (s->straight || !(s->entry[11] & 0x10)); i++) s->entry[28 + i] = e[24 + i];
    } else if (e[0] == KZ_EX_NAME && s->fits) {
        unsigned to = 0, most = 8;
        for (unsigned i = 0; i < s->length; i++) {
            uint8_t c = e[2 + 2 * i];
            if (c == '.' && to && most == 8) {
                to = 8;
                most = 11;
            } else if (e[3 + 2 * i] || c <= ' ' || c > '~' || c == '.' || to == most) {
                s->fits = false;
            } else {
                s->entry[to++] = c >= 'a' && c <= 'z' ? c - 32 : c;
            }
        }
        s->fits &= s->length > 0;
    }
    return !--s->left && s->fits && s->sum == s->wanted;
}

// And back. `bytes` is the size of a folder.
static inline void kz_ex_make(uint8_t *set, const uint8_t *entry, uint32_t bytes, bool straight)
{
    uint16_t sum = 0, hash = 0;
    uint8_t length = 0, *place = set + 32, *name = set + 64;
    for (unsigned i = 0; i < KZ_EX_SET; i++) set[i] = 0;
    for (unsigned i = 0; i < 11; i++) {
        if (i == 8 && entry[i] != ' ') name[2 + 2 * length++] = '.';
        if (entry[i] != ' ') name[2 + 2 * length++] = entry[i];
    }
    for (unsigned i = 0; i < 2u * length; i++) hash = kz_ex_sum(hash, name[2 + i]);
    set[0] = KZ_EX_FILE;
    set[1] = KZ_EX_ENTRIES - 1;
    set[4] = entry[11];
    for (unsigned i = 0; i < 12; i++) set[8 + i] = entry[22 + i % 4];           // made, changed and opened: time, day
    place[0] = KZ_EX_PLACE;
    place[1] = straight ? 3 : 1;
    place[3] = length;
    place[4] = (uint8_t)hash;
    place[5] = (uint8_t)(hash >> 8);
    place[20] = entry[26];
    place[21] = entry[27];
    place[22] = entry[20];
    place[23] = entry[21];
    for (unsigned i = 0; i < 4; i++) place[8 + i] = place[24 + i] = entry[11] & 0x10 ? (uint8_t)(bytes >> 8 * i) : entry[28 + i];
    name[0] = KZ_EX_NAME;
    for (unsigned i = 0; i < KZ_EX_SET; i++)
        if (i < 2 || i > 3) sum = kz_ex_sum(sum, set[i]);
    set[2] = (uint8_t)sum;
    set[3] = (uint8_t)(sum >> 8);
}
#endif
