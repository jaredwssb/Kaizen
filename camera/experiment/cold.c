// Emulator-only variant that starts the camera by itself. The boot ROM's card hook loads this whole
// program as FM_EXR2.BIN to 0x1d000000 and jumps to it. It never returns, so nothing of Fuji's runs.
// Build: build.py --linked=0x398000
#define KZ_XE2_COLD
#pragma clang diagnostic ignored "-Wunused-function"    // what borrows the camera from Fuji and gives it back
#include "resident.c"
#include "cold.h"
#include "finder.h"
#include "lens.h"
#include "cold_power.h"
#include "cold_card.h"
#ifdef KZ_PRISM
#include "prism.h"
#endif

// The vectors of both cores are at 0, and take their targets from the eight words behind them.
static void cold_vectors(void)
{
    for (unsigned i = 0; i < 8; i++) {
        REG(PAST_CACHE(4 * i)) = 0xe59ff018;
        REG(PAST_CACHE(0x20 + 4 * i)) = (uint32_t)kz_undefined;
    }
    REG(PAST_CACHE(0x28)) = (uint32_t)kz_svc;
    REG(PAST_CACHE(0x2c)) = (uint32_t)kz_prefetch_abort;
    REG(PAST_CACHE(0x30)) = (uint32_t)kz_data_abort;
    barrier();
}

// Core 1 starts with an interrupt, at the end of RAM, and goes from there where Fuji's software has
// its own start for it. From then on it does what core 0 leaves in SECOND.
void kaizen_second(void);
static void cold_second(void)
{
    enum { VECTORS = 0x3fff0000, START = 0x11800, LINE_120 = 1 << 24 };
    for (uint32_t at = 0; at < 0x40; at += 4) REG(PAST_CACHE(VECTORS + at)) = REG(PAST_CACHE(at));
    REG(PAST_CACHE(VECTORS + 0x20)) = START;
    REG(PAST_CACHE(START)) = 0xe51ff004;                /* ldr pc, the next word */
    REG(PAST_CACHE(START + 4)) = (uint32_t)kaizen_second;
    develop_flush();                                    /* also what core 0 has cleared */
    REG(0xfffb408c) = LINE_120;
    REG(0xfffb40cc) = LINE_120;
    REG(0xfffb40ac) = LINE_120;
    REG(0xfffb40ec) = LINE_120;
}

__attribute__((used)) void cold_main(void)
{
    for (uint32_t *p = __bss_start; p < __bss_end; p++) *p = 0;
    for (uint32_t at = 0x390000; at < 0x398000; at += 4) REG(PAST_CACHE(at)) = 0;     /* what the host and core 1 look at */
    clocks_release(1);                     /* uncached alias, before the first clock change */
    cold_vectors();
    cold_lines();
    STATE->per_ms = PER_MS;
    STATE->phase = KZ_WAITING;
    cold_pins();
    lamp(false, true);
    now = cold_clock();
    lens_early();
    cold_second();
    const uint8_t *factory = cold_factory(&now) ? factory_data() : NULL;
    TRACE(29) = tick(&now);
    if (factory) cold_screen(&now, factory);
    uint32_t woke = TRACE(30) = tick(&now);
    if (factory) lamp(true, true);
    cold_dials();
    if (!controller_date(&now, STORE->date)) STORE->date[1] = STORE->date[2] = 1;
    finder.place = STORE->date[4] + STORE->date[5];     /* somewhere else after each start */
    card_start(&now);
    settings_recall(PER_MS);
    bool tables = cold_tables(&now), sensor = tables && cold_sensor(&now);
    if (sensor) cold_live();
    else clocks_on(0x2c, 0x400e);               /* the receiver and the picture: everything else still looks at them */
    TRACE(31) = tick(&now) | (uint32_t)(factory != NULL) << 16 | (uint32_t)tables << 17 | (uint32_t)sensor << 18;
    if (factory && sensor) lamp(true, false);
    while (tick(&now) - woke < 123) lens_step(&ui, &exposure, tick(&now));
    // Where the modules look for what Fuji's software leaves them.
    FRAME_POINTER = OVERLAY;
    *(volatile uint8_t *)0x40cb6906u = 5;       /* brightness in the middle */
    FUJI_ISO = FUJI_TIMER = FUJI_DRIVE = REG(0x40cbf170u) = 0;
    for (uint32_t at = FINDER_OVERLAY; at < OVERLAY + SCREEN * 4; at += 4) REG(PAST_CACHE(at)) = 0;
    if (STORE->recalled == RECALL_DONE) kept_look = STORE->settings.choice[KZ_LOOK];
    STATE->ui = ui_start(&ui, &now, kept_look);
    if (STATE->ui) settings_use(&ui);
    ui.views.erases = KZ_MAY >= MAY_LENS;
    // The battery can have gone during an exposure. The shutter is closed then, as at the end of each one.
    if (KZ_MAY >= MAY_SHUTTER && !SHUTTER_IS_HELD && !SHUTTER_IS_OPEN) {
        // Finish recovery before any UI, card or shutter input can delay the brake.
        shutter_move(true, tick(&now));
        while (shutter.motor != MOTOR_OFF) shutter_step(&now, tick(&now));
    }
    exposure_start(&exposure);
    STATE->trouble = exposure.trouble;
    BACKLIGHT = backlight(&ui);
    LCD_LIGHT(1);
    STATE->phase = KZ_RUNNING;
    kz_on_own_stack();
}

// Memory as Fuji's software divides it, and both caches. For both cores.
__asm__(".pushsection .text.entry.memory,\"ax\",%progbits\n.balign 4\n"
        "kz_memory:\n"
        "   mrc p15, 0, r0, c1, c0, 0\n   bic r0, r0, #0x1000\n   bic r0, r0, #5\n"
        "   dsb\n   mcr p15, 0, r0, c1, c0, 0\n   isb\n"
        "   mov r1, #0\n   mov r2, #0\n"
        "   mrc p15, 0, r3, c0, c0, 4\n   ubfx r3, r3, #8, #8\n"
        "1: mcr p15, 0, r1, c6, c2, 0\n   mcr p15, 0, r2, c6, c1, 2\n   add r1, r1, #1\n   cmp r1, r3\n   blo 1b\n"
        "   adr r5, 3f\n   mov r1, #0\n"
        "2: ldm r5!, {r2, r3, r4}\n"
        "   mcr p15, 0, r1, c6, c2, 0\n   mcr p15, 0, r2, c6, c1, 0\n"
        "   mcr p15, 0, r3, c6, c1, 4\n   mcr p15, 0, r4, c6, c1, 2\n"
        "   add r1, r1, #1\n   cmp r1, #5\n   blo 2b\n"
        "   mov r1, #0\n   dsb\n   mcr p15, 0, r1, c15, c5, 0\n   mcr p15, 0, r1, c7, c5, 0\n"
        "   movw r2, #0x1005\n   orr r0, r0, r2\n   dsb\n   mcr p15, 0, r0, c1, c0, 0\n   isb\n"
        "   bx lr\n"
        // From, kind, size: cached RAM, the same past the caches, registers, and two small memories.
        "3: .word 0, 0x303, 0x3b, 0x40000000, 0x30c, 0x3b, 0x80000000, 0x305, 0x3d\n"
        "   .word 0xfff00000, 0x30c, 0x17, 0xffff0000, 0x303, 0x1f\n"
        ".popsection\n");

// First it copies itself to where it is linked, with the caches still off.
__attribute__((naked, section(".text.entry"))) void kaizen_main(void)
{
    __asm__("   cpsid if, #0x13\n"
            "   mrc p15, 0, r0, c1, c0, 0\n   bic r0, r0, #0x1000\n   bic r0, r0, #5\n"
            "   dsb\n   mcr p15, 0, r0, c1, c0, 0\n   isb\n"
            "   adr r1, kaizen_main\n   ldr r2, =kaizen_main\n   ldr r3, =__bss_start\n"
            "1: ldr r4, [r1], #4\n   str r4, [r2], #4\n   cmp r2, r3\n   blo 1b\n"
            "   bl kz_memory\n"
            "   ldr sp, =" STR(STACK_TOP) "\n   ldr pc, =cold_main\n"
            ".ltorg");
}

__attribute__((naked)) void kaizen_second(void)
{
    __asm__("   cpsid if, #0x13\n"
            "   bl kz_memory\n"
            "   ldr r4, =0x40394000\n"         /* struct second */
            "   ldr r5, =0xfffb4000\n   mov r6, #0x1000000\n"
            "   str r6, [r5, #0x8c]\n"         /* line 120 may wake it, */
            "1: str r6, [r5, #0xec]\n   dsb\n" /* also when core 0 pulls it from here on */
            "   ldr r2, [r4, #40]\n   cmp r2, #0\n   beq 2f\n"
            "   ldr sp, [r4, #44]\n   blx r2\n"
            "   mov r3, #0\n   dsb\n   str r3, [r4, #40]\n   dsb\n"
            "2: ldr r3, [r4, #16]\n   add r3, r3, #1\n   str r3, [r4, #16]\n   dsb\n"
            "   wfi\n   b 1b\n"
            ".ltorg");
}
_Static_assert((uint32_t)0x40394000 == 0x40394000u && offsetof(struct second, work) == 40 && offsetof(struct second, stack) == 44 &&
               offsetof(struct second, beats) == 16, "kaizen_second");
