#ifndef KZ_CALENDAR_H
#define KZ_CALENDAR_H
#include <stdint.h>

// Dates are six bytes, as Fuji's software has them: year from 2000, month, day, hour, minute, second.
static inline void kz_date_add(uint8_t d[6], uint32_t seconds)
{
    static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    uint32_t s = d[5] + seconds, m = d[4] + s / 60, h = d[3] + m / 60, more = h / 24;
    d[5] = (uint8_t)(s % 60);
    d[4] = (uint8_t)(m % 60);
    d[3] = (uint8_t)(h % 24);
    for (; more && d[1] - 1u < 12; more--) {
        uint32_t last = days[d[1] - 1] + (d[1] == 2 && !(d[0] & 3));    // right until 2099
        if (d[2]++ < last) continue;
        d[2] = 1;
        if (d[1]++ < 12) continue;
        d[1] = 1;
        d[0]++;
    }
}

// "2026:12:25 13:45:31"
static inline void kz_date_text(char to[19], const uint8_t d[6])
{
    for (unsigned i = 0; i < 19; i++) to[i] = "2000:00:00 00:00:00"[i];
    for (unsigned i = 0; i < 6; i++) {
        to[2 + 3 * i] = (char)('0' + d[i] / 10 % 10);
        to[3 + 3 * i] = (char)('0' + d[i] % 10);
    }
}
#endif
