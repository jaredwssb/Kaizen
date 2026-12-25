#ifndef KZ_CARD_H
#define KZ_CARD_H
#include <stdbool.h>
#include <stdint.h>

// Read-only FAT32 and exFAT, short DCF names. Keep the highest numbered 256 exposures.
enum { KZ_SECTOR = 512, KZ_ALBUM = 256 };
typedef bool (*kz_read_block)(void *, uint32_t, uint8_t *);
typedef bool (*kz_read_run)(void *, uint32_t sector, uint32_t count, uint8_t *);
enum kz_kind { KZ_JPG, KZ_RAF, KZ_DNG };
// `memory` holds a photo that is not on the card yet.
struct kz_file { uint32_t number, first, size; enum kz_kind kind; bool straight /* without the FAT */; const uint8_t *memory; };
// Where a FAT32 or exFAT volume has its parts, in sectors of the card.
struct kz_volume {
    uint32_t fat, fat_size, copies, data, per_cluster, info /* 0 for none */;
    uint32_t root, last;            // clusters
    bool ex;                        // exFAT
};
struct kz_card {
    kz_read_block read;
    void *device;
    uint32_t fat, data, last, per_cluster, budget;
    bool ex;
    uint32_t table;                 // the FAT sector in `links`, 0 for none
    uint8_t links[KZ_SECTOR];
    uint16_t count;
    struct kz_file files[KZ_ALBUM];
};
struct kz_stream {
    struct kz_card *card;
    const uint8_t *memory;
    uint32_t cluster, sector, pos, remaining;
    bool straight;
    uint8_t block[KZ_SECTOR];
};
// Finds the volume at sector 0 or in the first partition. `block` is for one sector.
bool kz_mount(struct kz_volume *v, kz_read_block read, void *device, uint32_t sectors, uint8_t *block);
bool kz_scan(struct kz_card *c, kz_read_block read, void *device, uint32_t sectors);
// Adds a file from memory, until the next scan: with this number in the newest folder, or 0 for the next one.
void kz_add(struct kz_card *c, uint32_t number, const uint8_t *memory, uint32_t size, enum kz_kind kind);
bool kz_open(struct kz_stream *s, struct kz_card *c, unsigned index);
unsigned kz_read(struct kz_stream *s, uint8_t *dst, unsigned n);
// The rest of the current sector in place, or the next one. 0 at the end.
unsigned kz_block(struct kz_stream *s, const uint8_t **data);
// Follows the file's clusters without reading what is in between.
bool kz_skip(struct kz_stream *s, uint32_t n);
// The rest of a file on the card, with as many sectors at once as follow each other. The next
// sector goes to `to`, and what is left of the current one right in front of it. Returns where
// the rest starts, or NULL. The stream has nothing more then.
uint8_t *kz_load(struct kz_stream *s, uint8_t *to, uint32_t room, kz_read_run run);
#endif
