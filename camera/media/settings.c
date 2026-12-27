#include "settings.h"

enum { NAME = 8, COUNT = NAME, CHOICES = COUNT + 4, SUM = KZ_RECORD - 4 };
// The last character is the version. These numbers are on cards: when one gets another meaning or another
// place, the version has to change too, and kz_settings_read has to know what the older one meant.
static const char record_name[] = "KAIZEN 2";
_Static_assert(KZ_LOOK == 0 && KZ_ISO == 1 && KZ_DRIVE == 2 && KZ_FRAME == 3 && KZ_ROWS == 4, "places in a record");
_Static_assert(KZ_NATIVE == 0 && KZ_HALF == 1 && KZ_SQUARE == 2 && KZ_PANAVISION == 3 && KZ_XPAN == 4, "frames in a record");
_Static_assert(KZ_ONE == 0 && KZ_BURST == 1 && KZ_IN_2_S == 2 && KZ_IN_10_S == 3 && KZ_DRIVE_COUNT == 4, "drives in a record");

static uint32_t record_get(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void record_put(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i);
}
static uint32_t record_sum(const uint8_t *record)
{
    uint32_t v = 0x811c9dc5u;
    for (unsigned i = 0; i < SUM; i++) v = (v ^ record[i]) * 0x01000193u;
    return v;
}

static uint32_t record_whole(const uint8_t *record)
{
    if (record[NAME - 1] != '1' && record[NAME - 1] != '2') return 0;
    for (unsigned i = 0; i < NAME - 1; i++)
        if (record[i] != (uint8_t)record_name[i]) return 0;
    return record_get(record + SUM) == record_sum(record) ? record_get(record + COUNT) : 0;
}

uint32_t kz_settings_read(const uint8_t *records, struct kz_settings *s)
{
    uint32_t a = record_whole(records), b = record_whole(records + KZ_RECORD);
    if (!a && !b) return 0;
    const uint8_t *record = records + (b > a ? KZ_RECORD : 0), *from = record + CHOICES;
    for (unsigned i = 0; i < KZ_FRAME; i++, from++) {
        // Both v1 layouts agree on One. Only the Burst build wrote 3 (10 s).
        // Codes 1 and 2 are ambiguous. Never inherit a caller's Burst selection.
        if (i == KZ_DRIVE && record[NAME - 1] == '1') {
            s->choice[i] = *from == 3 ? KZ_IN_10_S : KZ_ONE;
            continue;
        }
        if (*from < kz_row_count(i)) s->choice[i] = *from;
    }
    // The first reserved byte was always zero. Leave the original seven bytes in place.
    s->choice[KZ_FRAME] = record[NAME - 1] == '2' && from[4] < KZ_FRAMES ? from[4] : KZ_NATIVE;
    if (from[0] <= 2) s->setup.files = from[0];
    if (from[1] <= 4) s->setup.brightness = (int8_t)(from[1] - 2);
    s->last = (uint16_t)(from[2] | from[3] << 8);
    return b > a ? b : a;
}

void kz_settings_write(uint8_t *record, const struct kz_settings *s, uint32_t count)
{
    for (unsigned i = 0; i < KZ_RECORD; i++) record[i] = 0;
    for (unsigned i = 0; i < NAME; i++) record[i] = (uint8_t)record_name[i];
    record_put(record + COUNT, count);
    uint8_t *to = record + CHOICES;
    for (unsigned i = 0; i < KZ_FRAME; i++) *to++ = s->choice[i];
    *to++ = s->setup.files;
    *to++ = (uint8_t)(s->setup.brightness + 2);
    *to++ = (uint8_t)s->last;
    *to++ = (uint8_t)(s->last >> 8);
    *to = s->choice[KZ_FRAME];
    record_put(record + SUM, record_sum(record));
}
