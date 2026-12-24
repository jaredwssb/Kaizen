/* Leaving ISO and the self-timer as they were chosen in Kaizen, so photos get them. This is what
 * Fuji's own menu does, and only its UI task may do it: that task's loop takes one detour through
 * fuji_detour between two events. The camera keeps the settings, like any made in its menu. */
#define FUJI_LOOP_WORD 0xeaffff23u
#define FUJI_LOOP REG(0x40f9ecf4u)                      /* "b 0xf9e988", after an event is handled */
enum { FUJI_SET_ISO = 0x1d7, FUJI_SET_TIMER = 0x1d2 };
enum fuji_give { FUJI_NOTHING, FUJI_WAITING, FUJI_WORKING, FUJI_GIVEN, FUJI_WITHDRAWN, FUJI_UNKNOWN_CODE };

static struct {
    volatile uint32_t state;
    uint32_t home, core;                                /* which core it was given on, and taken on */
    uint32_t count, setting[2], code[2];
} fuji;

static uint32_t fuji_core(void)
{
    uint32_t core;
    __asm__ volatile("mrc p14, 0, %0, c2, c0, 0" : "=r"(core));
    return core;
}

static void fuji_loop(uint32_t word)                    /* on core 0, which runs that task */
{
    FUJI_LOOP = word;
    barrier();
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n mcr p15, 0, %0, c7, c5, 6\n dsb\n isb" :: "r"(0) : "memory");
}

void fuji_detour(void);
__asm__(".pushsection .text.fuji,\"ax\",%progbits\n.balign 4\n"
        "fuji_detour:\n"
        "   push {r0-r3, ip, lr}\n"
        "   bl fuji_apply\n"
        "   pop {r0-r3, ip, lr}\n"
        "   ldr pc, =0xf9e988\n"
        ".ltorg\n.popsection\n");

__attribute__((used)) void fuji_apply(void)
{
    uint32_t (*key)(uint32_t, uint32_t, uint32_t, uint32_t) =
        (uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))0x8a1790;
    void (*apply)(uint32_t, uint32_t) = (void (*)(uint32_t, uint32_t))0x10978e4;
    void (*use)(void) = (void (*)(void))0x105caf8;      /* tell the recorder */

    fuji.state = FUJI_WORKING;
    fuji_loop(FUJI_LOOP_WORD);
    fuji.core = fuji_core();
    for (uint32_t i = 0; i < fuji.count; i++)
        apply(fuji.setting[i], key(fuji.setting[i], fuji.code[i], 3, 0));
    use();
    fuji.state = FUJI_GIVEN;
}

/* With Fuji paused. Only what differs from Fuji's choice, which can be finer than Kaizen's. */
static void fuji_leave(const struct ui *u)
{
    static const uint8_t isos[KZ_ISO_COUNT] = { 0, 10, 13, 16, 19, 22, 25 }, timers[KZ_TIMER_COUNT] = { 0, 2, 1 };
    uint32_t iso = u->menu.committed[KZ_ISO], timer = u->menu.committed[KZ_TIMER];
    fuji.state = FUJI_NOTHING;
    fuji.count = 0;
    fuji.home = fuji_core();
    if (iso != u->iso && iso < KZ_ISO_COUNT) {
        fuji.setting[fuji.count] = FUJI_SET_ISO;
        fuji.code[fuji.count++] = isos[iso];
    }
    if (timer != u->timer && timer < KZ_TIMER_COUNT) {
        fuji.setting[fuji.count] = FUJI_SET_TIMER;
        fuji.code[fuji.count++] = timers[timer];
    }
    if (!fuji.count)
        return;
    if (FUJI_LOOP != FUJI_LOOP_WORD) {
        fuji.state = FUJI_UNKNOWN_CODE;
        return;
    }
    fuji.state = FUJI_WAITING;
    fuji_loop(0xea000000 | (((uint32_t)fuji_detour - 0xf9ecf4 - 8) >> 2 & 0xffffff));
}

/* With Fuji running: until its UI task has been there, or without it after 2 s. The detour never
 * outlives this, so the next Kaizen can load over it. */
static void fuji_wait(void)
{
    void (*delay)(uint32_t) = (void (*)(uint32_t))0x9cf9e0;     /* 10 ms ticks */
    uint32_t cpsr;
    for (int i = 0; i < 200 && fuji.state == FUJI_WAITING; i++) delay(1);
    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(cpsr) :: "memory");
    if (fuji.state == FUJI_WAITING) {
        fuji_loop(FUJI_LOOP_WORD);
        fuji.state = FUJI_WITHDRAWN;
    }
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
    while (fuji.state == FUJI_WORKING) delay(1);
}
