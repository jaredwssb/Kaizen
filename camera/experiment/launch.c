#include <stdint.h>

// X-E2 4.11 emulator only. Restore the UI task's branch before starting Kaizen.
__attribute__((used)) void launch_resident(void)
{
    *(volatile uint32_t *)0x40f9ecf4 = 0xeaffff23u;
    __asm__ volatile("dsb\n mcr p15,0,%0,c7,c5,0\n mcr p15,0,%0,c7,c5,6\n dsb\n isb" :: "r"(0) : "memory");
    void (*set_option)(uint32_t, uint32_t) = (void *)0x10978e4;
    void (*apply)(void) = (void *)0x105caf8;
    unsigned char (*start)(uint32_t) = (void *)0x398000;
    set_option(0xab, 0); // Release without a lens.
    if (*(volatile uint32_t *)0x40393000 == 1)
        set_option(612, 1); // Electronic shutter for the continuous-drive rehearsal.
    uint32_t slowest = *(volatile uint32_t *)0x40393008;
    if (slowest) { // For Auto ISO: a menu key and one, so 1 is 1/500 s.
        set_option(0x1d7, 28);
        set_option(0x1fa, slowest - 1);
    }
    apply();
    *(volatile uint32_t *)0x40393004 = 100 + start(0);
}

__attribute__((naked, section(".text.entry"))) void kaizen_main(void)
{
    __asm__("push {r0-r3,ip,lr}\n bl launch_resident\n pop {r0-r3,ip,lr}\n ldr pc, =0xf9e988\n .ltorg");
}
