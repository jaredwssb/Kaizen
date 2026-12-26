#ifndef KZ_SETTINGS_H
#define KZ_SETTINGS_H
#include "../views.h"

// What Kaizen remembers: the kept choices of the Q menu and of Setup. They are in a small file on
// the card, as two records that are written in turn. If the power goes while one is
// written, the other one still has what was there before.
struct kz_settings {
    uint8_t choice[KZ_ROWS];
    struct kz_preferences setup;
    uint16_t last;                  // photo's number, so that an empty card does not start at 1 again
};
enum { KZ_RECORD = 512, KZ_RECORDS = 2 };
// The choices only.
static inline bool kz_same_settings(const struct kz_settings *a, const struct kz_settings *b)
{
    for (unsigned i = 0; i < KZ_ROWS; i++)
        if (a->choice[i] != b->choice[i]) return false;
    return kz_same_preferences(a->setup, b->setup);
}
// The count of the newest record that is whole. 0 if there is none, and then `s` stays as it is.
// So does each choice that this Kaizen does not have, except that an ambiguous or invalid version 1 drive becomes One.
uint32_t kz_settings_read(const uint8_t *records, struct kz_settings *s);
// Fills a record. Number `count` goes to place count % 2.
void kz_settings_write(uint8_t *record, const struct kz_settings *s, uint32_t count);
#endif
