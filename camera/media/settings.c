#include "settings.h"

enum { NAME = 8, COUNT = NAME, CHOICES = COUNT + 4, SUM = KZ_RECORD - 4 };
static const char record_name[] = "KAIZEN 2";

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
    for (unsigned i = 0; i < KZ_ROWS; i++, from++) {
        unsigned choice = *from;
        // Version 1 used 1 and 2 for the timers. A short-lived build reused those codes
        // for Burst and 2 s. Prefer the original timers over an unintended burst.
        if (record[NAME - 1] == '1' && i == KZ_DRIVE && (choice == 1 || choice == 2)) choice++;
        if (choice < kz_row_count(i)) s->choice[i] = (uint8_t)choice;
    }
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
    for (unsigned i = 0; i < KZ_ROWS; i++) *to++ = s->choice[i];
    *to++ = s->setup.files;
    *to++ = (uint8_t)(s->setup.brightness + 2);
    *to++ = (uint8_t)s->last;
    *to = (uint8_t)(s->last >> 8);
    record_put(record + SUM, record_sum(record));
}
