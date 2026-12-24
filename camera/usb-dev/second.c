/* Stop core 1 of a running X-E2 4.11, pause core 0 too, wait, then let both go on.
 * Each kernel's own tick count shows whether that core still ran. RAM only. */
#include "machine.h"

struct job {
    uint32_t magic, hold_ms, counts_per_ms;             /* in */
    uint32_t result, stopped, released, park_counts, held_ms;   /* out; statuses are enum second_status */
    uint32_t before0, before1, during0, during1;        /* tick counts gained while running and held */
    uint32_t beats, cpsr1, sp1, core1, midr1, nesting1, irq_lock, cpsr0;
};

static uint32_t wait(uint32_t per_ms, uint32_t ms)
{
    struct clock c = start_clock(per_ms);
    while (tick(&c) < ms) {}
    return c.ms;
}

__attribute__((section(".text.entry"))) unsigned char kaizen_main(struct job *j)
{
    struct second *s = SECOND;
    struct clock c;
    uint32_t zero, one;

    j->result = 1;
    if (j->magic != 0x4b5a3253 || !j->counts_per_ms || !PERIOD)
        return 0;
    zero = TICKS_CORE0; one = TICKS_CORE1;
    wait(j->counts_per_ms, 50);
    j->before0 = TICKS_CORE0 - zero;
    j->before1 = TICKS_CORE1 - one;

    c = start_clock(j->counts_per_ms);
    j->stopped = stop_second(j->counts_per_ms, 200);
    tick(&c);
    j->park_counts = c.ms * c.per_ms + c.part;
    if (j->stopped != SECOND_OK)
        return 0;
    __asm__ volatile("mrs %0, cpsr" : "=r"(j->cpsr0));
    __asm__ volatile("cpsid i" ::: "memory");
    j->nesting1 = REG(0xfff0090c);
    j->irq_lock = REG(0xfff00c00);
    zero = TICKS_CORE0; one = TICKS_CORE1;
    j->held_ms = wait(j->counts_per_ms, j->hold_ms);
    j->during0 = TICKS_CORE0 - zero;
    j->during1 = TICKS_CORE1 - one;
    j->beats = s->beats;
    j->released = release_second(j->counts_per_ms, 100);
    if (!(j->cpsr0 & 0x80))
        __asm__ volatile("cpsie i" ::: "memory");
    j->cpsr1 = s->cpsr; j->sp1 = s->sp; j->core1 = s->core; j->midr1 = s->midr;
    j->result = 0;
    return 0;
}
