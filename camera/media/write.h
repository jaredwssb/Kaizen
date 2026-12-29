#ifndef KZ_WRITE_H
#define KZ_WRITE_H
#include "card.h"
#include "settings.h"

// New photos on a FAT32 or exFAT card, next to those of Fuji's cameras: DCIM/100_FUJI/DSCF0001.JPG.
// It only ever adds, but for Kaizen's pending photos, settings and kz_erase. A file's data goes first, then its place in both copies of the FAT, or in
// exFAT's map of what is taken, and its name last, so whatever stops it in between, no photo is damaged and no broken one appears.
// On exFAT a folder never grows, because that would change the entry it has itself. The next photo gets a new folder.
enum { KZ_RUNS = 1100 /* pieces of a file. A DNG has at most 1047 clusters of 32 KB */,
       KZ_WINDOW = 32 /* sectors of the FAT or a folder at once */ };
typedef bool (*kz_write_run)(void *, uint32_t sector, uint32_t count, const uint8_t *);
enum kz_written { KZ_WRITTEN, KZ_CARD_FULL, KZ_CARD_LOST /* or a file system that is not right */ };
struct kz_writer {
    kz_read_run read;
    kz_write_run write;
    void *device;
    uint32_t sectors;               // of the card
    uint32_t last;                  // the number of the last photo, on whichever card: 1 to 9999, or 0
    uint8_t date[6];                // year from 2000, month, day, hour, minute, second
    struct kz_volume volume;
    uint32_t spare;                 // clusters to leave free while staging a source
    uint32_t from;                  // the cluster to look for room from
    uint32_t folder, place[2];      // its number, where it starts, and its size if it does not need the FAT
    uint32_t map;                   // exFAT: a bit for each cluster
    bool straight;                  // the last new file does not need the FAT
    bool unread;                    // the card did not give a sector
    uint32_t window, filled;        // the first sector in `block`, and how many
    uint32_t dirty[2];              // which of them have changed
    struct { uint32_t first, count; } runs[KZ_RUNS];
    uint8_t block[KZ_WINDOW * KZ_SECTOR] __attribute__((aligned(32)));
};

// Prepares the card for one more photo: looks at what is there, makes folders if it has to, and
// says which number is next, 1 to 9999.
enum kz_written kz_write_begin(struct kz_writer *w, uint32_t *number);
// Also leave space for the finished files while the temporary source still exists.
enum kz_written kz_stage_begin(struct kz_writer *w, uint32_t *number, uint32_t output_bytes);
// Adds DSCF and this number with an extension such as "JPG". The rest of the data's last sector is written too.
enum kz_written kz_write_file(struct kz_writer *w, uint32_t number, const char *extension, const uint8_t *data, uint32_t bytes);
// KZFXnnnn.JPG or .DNG is readable while pending. KZQ is the original mosaic queue.
enum kz_written kz_stage_file(struct kz_writer *w, uint32_t n, bool dng, const uint8_t *data, uint32_t bytes);
enum kz_source { KZ_MOSAIC, KZ_MARKED_JPEG, KZ_MARKED_DNG };
// A successful search with number zero means there is no work.
struct kz_pending {
    uint32_t folder, number, sector, offset, first, bytes;
    bool straight;
    enum kz_source source;
};
bool kz_pending_find(struct kz_writer *w, struct kz_pending *p);
bool kz_pending_load(struct kz_writer *w, const struct kz_pending *p, uint8_t *data, uint32_t capacity);
bool kz_pending_read(struct kz_writer *w, struct kz_pending *p, uint8_t *data, uint32_t bytes);
bool kz_pending_open(struct kz_writer *w, const struct kz_pending *p, uint32_t *stored);
// Check a pre-existing output against the regenerated header before accepting it.
bool kz_pending_matches(struct kz_writer *w, uint32_t number, unsigned kind, const uint8_t *data, uint32_t bytes);
bool kz_pending_finish(struct kz_writer *w, const struct kz_pending *p, uint32_t required);
// Settings in KAIZEN.SET in the card's root. The file stays in its place, so a change writes one sector of it and
// nothing else. False if there are none to read, and then `s` stays as it is.
bool kz_recall(struct kz_writer *w, struct kz_settings *s);
enum kz_written kz_keep(struct kz_writer *w, const struct kz_settings *s);
// Takes everything off the card but FM_EXR2.BIN, which starts Kaizen, the settings and the card's name. These
// are there at any moment, and so is a file system. `last` is the highest number of the photos that were there, or more.
// A card that can be read but has no file system gets FAT32.
enum kz_written kz_erase(struct kz_writer *w);
#endif
