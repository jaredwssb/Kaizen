/* What programs loaded into a running X-E2 4.11 share: the clock, and stopping core 1.
 * Every address is stock 4.11. Build with build.py --linked. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define TIMER REG(0xfff91000u)
#define PERIOD REG(0xfff91004u)
#define TICKS_CORE0 REG(0xfff004c4u)    /* each kernel's own time in ms; its timer interrupt adds 10 */
#define TICKS_CORE1 REG(0xfff00ac4u)

/* Milliseconds from Fuji's free-running tick timer. It counts up on the camera and down in
 * the emulator, so the direction is measured first.
 * Call at least once per period; a longer gap only makes the clock run slow. */
struct clock { uint32_t last, part, ms, per_ms, period; bool down; };

static uint32_t tick(struct clock *c)
{
    uint32_t now = TIMER;
    uint32_t from = c->down ? now : c->last, to = c->down ? c->last : now;
    c->part += to >= from ? to - from : to + c->period - from;
    c->last = now;
    while (c->part >= c->per_ms) {
        c->part -= c->per_ms;
        c->ms++;
    }
    return c->ms;
}

static struct clock start_clock(uint32_t per_ms)
{
    int falls = 0;
    uint32_t last = TIMER;
    for (int i = 0; i < 100000 && falls < 16 && falls > -16; i++) {     /* a reload flips only one */
        uint32_t now = TIMER;
        falls += now < last ? 1 : now > last ? -1 : 0;
        last = now;
    }
    return (struct clock){ last, 0, 0, per_ms, PERIOD, falls > 0 };
}

/* Core 1 is stopped by one ordinary job for its stock worker, at the priority stock uses to
 * hold core 1 during a capture. The job masks core 1's interrupts and spins until released,
 * then returns, so stock frees the worker itself. Its code and state stay in RAM that stock
 * never uses: a job that core 1 picks up late still finds them, sees it was called off and
 * returns. Both cores use uncached addresses for it, except that core 1 drops its instruction
 * cache and then waits from the cached one. */
struct second {
    volatile uint32_t live, started, parked, left, beats, cpsr, sp, core, midr, nonce;
    volatile uint32_t work, stack;          /* emulator only: a function for core 1, 0 when it is done */
};
#define SECOND ((struct second *)0x40394000u)
#define SECOND_CODE ((volatile uint32_t *)0x40394100u)
struct worker { uint32_t channel, core, result, kind, selector; };
#define WORKERS ((volatile struct worker *)0x40bfb6b0u)
#define WORKER_PAYLOAD(i) ((volatile uint32_t *)(0x40d1ff08u + (i) * 0x10cu))
enum { WORKER_COUNT = 5, CORE1_FREE = 182 /* semaphore: free core 1 workers */ };
enum second_status { SECOND_OK, SECOND_BUSY = 2, SECOND_LATE, SECOND_STUCK };

#ifdef KZ_XE2_EMULATOR
#define SECOND_WORKS \
        "   ldr r2, [r4, #40]\n" \
        "   cmp r2, #0\n" \
        "   beq 5f\n" \
        "   ldr sp, [r4, #44]\n" \
        "   blx r2\n" \
        "   ldr sp, [r4, #24]\n" \
        "   mov r3, #0\n" \
        "   dsb\n" \
        "   str r3, [r4, #40]\n" \
        "   dsb\n" \
        "   ldr r3, [r4, #16]\n" \
        "5:\n"
#else
#define SECOND_WORKS
#endif

extern const uint32_t second_job[], second_job_end[];
__asm__(".pushsection .text.second,\"ax\",%progbits\n"
        ".balign 4\n"
        "second_job:\n"                     /* r0: payload { nonce, struct second * } */
        "   push {r4, r5, r6, lr}\n"
        "   ldr r5, [r0]\n"
        "   ldr r4, [r0, #4]\n"
        "   str r5, [r4, #4]\n"             /* started, then look whether it is still wanted */
        "   dsb\n"
        "   ldr r2, [r4]\n"
        "   cmp r2, r5\n"
        "   bne 3f\n"
        "   mrs r6, cpsr\n"
        "   cpsid if\n"
        "   str r6, [r4, #20]\n"
        "   str sp, [r4, #24]\n"
        "   mrc p14, 0, r2, c2, c0, 0\n"    /* what stock tells the cores apart by */
        "   str r2, [r4, #28]\n"
        "   mrc p15, 0, r2, c0, c0, 0\n"
        "   str r2, [r4, #32]\n"
        "   mov r3, #0\n"
        "   str r3, [r4, #16]\n"
        "   dsb\n"
        "   mcr p15, 0, r3, c7, c5, 0\n"    /* wait in the instruction cache, off the memory bus */
        "   dsb\n"
        "   isb\n"
        "   adr r2, 1f\n"
        "   bic r2, r2, #0x40000000\n"
        "   str r5, [r4, #8]\n"             /* parked */
        "   bx r2\n"
        "1: add r3, r3, #1\n"
        "   str r3, [r4, #16]\n"
        "   dsb\n"                          /* or the write buffer keeps the count to itself */
        SECOND_WORKS
        "   mov r2, #1024\n"
        "2: subs r2, r2, #1\n"
        "   bne 2b\n"
        "   ldr r2, [r4]\n"
        "   cmp r2, r5\n"
        "   beq 1b\n"
        "   dsb\n"
        "   msr cpsr_c, r6\n"
        "3: str r5, [r4, #12]\n"            /* left */
        "   dsb\n"
        "   mov r0, #0\n"
        "   pop {r4, r5, r6, pc}\n"
        "second_job_end:\n"
        ".popsection\n");

static void barrier(void) { __asm__ volatile("dsb" ::: "memory"); }

/* Is a job of ours still in core 1's hands? Then its code and state must not change. */
static bool second_outstanding(void)
{
    for (int i = 0; i < WORKER_COUNT; i++)
        if (WORKERS[i].core == 1 && WORKERS[i].kind && WORKER_PAYLOAD(i)[1] == (uint32_t)SECOND)
            return true;
    return false;
}

/* Call with interrupts on, before pausing core 0. Returns once core 1 has stopped, or gives
 * up after `patience` ms with core 1 left to stock. */
static enum second_status stop_second(uint32_t per_ms, uint32_t patience)
{
    int (*take)(uint32_t) = (int (*)(uint32_t))0x9d07d0;    /* returns at once if none is free */
    int (*give)(uint32_t) = (int (*)(uint32_t))0x9d08f8;
    void (*submit)(uint32_t core, uint32_t priority, uint32_t job, const void *payload, uint32_t size) =
        (void (*)(uint32_t, uint32_t, uint32_t, const void *, uint32_t))0x950cb4;
    struct second *s = SECOND;
    struct clock c;
    uint32_t payload[2];

    if (second_outstanding())
        return SECOND_STUCK;
    if (take(CORE1_FREE))       /* submit() itself would wait forever */
        return SECOND_BUSY;
    give(CORE1_FREE);
    for (int i = 0; i < second_job_end - second_job; i++)
        SECOND_CODE[i] = second_job[i];
    payload[0] = (s->nonce + 1) | 1;
    if (payload[0] == s->started) payload[0] += 2;
    payload[1] = (uint32_t)s;
    s->nonce = payload[0];
    s->started = s->parked = s->left = s->beats = s->work = 0;
    s->live = payload[0];
    barrier();
    submit(1, 1, (uint32_t)SECOND_CODE, payload, sizeof payload);
    c = start_clock(per_ms);
    while (s->parked != payload[0])
        if (tick(&c) >= patience) {
            s->live = 0;
            barrier();
            return SECOND_LATE;
        }
    return SECOND_OK;
}

/* Let core 1 return to stock. Works with core 0 paused. */
static enum second_status release_second(uint32_t per_ms, uint32_t patience)
{
    struct second *s = SECOND;
    struct clock c = start_clock(per_ms);
    s->live = 0;
    barrier();
    while (s->left != s->nonce)
        if (tick(&c) >= patience)
            return SECOND_STUCK;
    return SECOND_OK;
}
