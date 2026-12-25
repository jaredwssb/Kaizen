#ifndef KAIZEN_XE2_CLOCKS_H
#define KAIZEN_XE2_CLOCKS_H
// The clocks of the chip's blocks. Some registers have bits for blocks that core 0 uses and for others that
// core 1 uses, and a change is a read and a write. So only one core at a time does that (Peterson's lock).
// Needs REG() and barrier() of machine.h.
#include <stdint.h>

#define CLOCKS(at) REG(0xfff88000u + (at))
#define PAST_CACHE(at) ((at) | 0x40000000u)

static uint32_t second_stack[2048] __attribute__((aligned(32)));    // core 1's, in cache lines that nobody else uses

// The cores have no number that they could read. Core 1 is the one with this stack.
static uint32_t core_here(void) { return (uint32_t)__builtin_frame_address(0) - (uint32_t)second_stack < sizeof second_stack; }

static struct clocks_lock { uint32_t wants[2], waits; } __attribute__((aligned(32))) clocks_memory;

static void clocks_change(uint32_t at, uint32_t off, uint32_t on)
{
    volatile struct clocks_lock *lock = (volatile struct clocks_lock *)PAST_CACHE((uint32_t)&clocks_memory);
    uint32_t core = core_here();
    lock->wants[core] = 1;
    barrier();
    lock->waits = core;
    barrier();
    while (lock->wants[!core] && lock->waits == core) {}
    CLOCKS(at) = (CLOCKS(at) & ~off) | on;
    barrier();
    lock->wants[core] = 0;
    barrier();
}
static void clocks_on(uint32_t at, uint32_t bits) { clocks_change(at, 0, bits); }
static void clocks_off(uint32_t at, uint32_t bits) { clocks_change(at, bits, 0); }
#endif
