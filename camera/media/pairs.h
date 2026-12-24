#ifndef KZ_PAIRS_H
#define KZ_PAIRS_H
#include <stdint.h>

// Two signed 16-bit numbers in one word, the first in the low half. The Cortex-R4 has
// instructions for them. Elsewhere the same results come from plain C.
typedef uint32_t __attribute__((may_alias)) kz_pair;

static inline uint32_t pair_make(uint32_t low, uint32_t high) { return (low & 0xffff) | high << 16; }
static inline uint32_t pair_lows(uint32_t a, uint32_t b) { return (a & 0xffff) | b << 16; }
static inline uint32_t pair_highs(uint32_t a, uint32_t b) { return a >> 16 | (b & 0xffff0000u); }
#ifdef __ARM_FEATURE_DSP
#include <arm_acle.h>
static inline uint32_t pair_add(uint32_t a, uint32_t b) { return (uint32_t)__sadd16((int32_t)a, (int32_t)b); }
static inline uint32_t pair_sub(uint32_t a, uint32_t b) { return (uint32_t)__ssub16((int32_t)a, (int32_t)b); }
// Low or high half times a 32-bit number, without the last 16 bits.
static inline int32_t pair_low_times(uint32_t a, int32_t k) { return __smulwb(k, (int32_t)a); }
static inline int32_t pair_high_times(uint32_t a, int32_t k) { return __smulwt(k, (int32_t)a); }
static inline int32_t pair_dot(uint32_t a, uint32_t b) { return __smuad((int32_t)a, (int32_t)b); }
#else
static inline uint32_t pair_add(uint32_t a, uint32_t b) { return pair_make(a + b, (a >> 16) + (b >> 16)); }
static inline uint32_t pair_sub(uint32_t a, uint32_t b) { return pair_make(a - b, (a >> 16) - (b >> 16)); }
static inline int32_t pair_low_times(uint32_t a, int32_t k) { return (int32_t)((int64_t)k * (int16_t)a >> 16); }
static inline int32_t pair_high_times(uint32_t a, int32_t k) { return (int32_t)((int64_t)k * (int16_t)(a >> 16) >> 16); }
static inline int32_t pair_dot(uint32_t a, uint32_t b)
{
    return (int16_t)a * (int16_t)b + (int16_t)(a >> 16) * (int16_t)(b >> 16);
}
#endif
static inline uint32_t pair_scale(uint32_t a, int32_t k)
{
    return pair_make((uint32_t)pair_low_times(a, k), (uint32_t)pair_high_times(a, k));
}
#endif
