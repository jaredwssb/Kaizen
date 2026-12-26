// X-E2 4.11 emulator only. The mechanical shutter. In live view it is open. A motor closes it and
// tensions its springs, then two magnets hold the curtains until the receiver's timing outputs let
// each one go. The motor opens it again. Pins, order and waits are those of Fuji's software.
#include "../xe2/shutter.h"

#define PIN_SET(port, pin, high) (REG(0xfff89000u + (port) * 0x40u) = 0x10000u << (pin) | (uint32_t)(high) << (pin))
#define PIN_USE(port, pin, what) (REG(0xfff8900cu + (port) * 0x40u + ((pin) >> 3) * 4u) = 0x30000u << 2 * ((pin) & 7) | (uint32_t)(what) << 2 * ((pin) & 7))
// What a pin does: what software says, the frame clock to the sensor, or a timing output.
enum { PIN_PLAIN, PIN_SPECIAL };
#define CURTAIN(n) (0xc4u + (n) * 0x14u)        /* the first and the second. Bit 31 is the output, 16 starts it */
#define SHUTTER_IS_OPEN (PORT(0) >> 9 & 1)
#define SHUTTER_IS_HELD (PORT(0) >> 6 & 1)      /* falls when the first curtain is across */
enum { SHUTTER_POWER_MS = 1, SHUTTER_SUPPLY_MS = 7, SHUTTER_MOST_MS = 80, SHUTTER_CALM_MS = 12, SHUTTER_BRAKE_MS = 35,
       FLASH_MS = 10 };

static struct {
    enum { MOTOR_OFF, MOTOR_WAITS, MOTOR_POWERED, MOTOR_RUNS, MOTOR_BRAKES } motor;
    uint32_t since, flash;
    bool opens, flashing, broken /* it did not do what it should */;
} shutter;

// One runs it and both brake. The second alone would run it backwards, so it never is.
static void motor_set(bool one, bool two)
{
    if (KZ_MAY < MAY_SHUTTER) return;
    if (one) PIN_SET(1, 1, 1);
    PIN_SET(1, 2, two);
    if (!one) PIN_SET(1, 1, 0);
}

static void shutter_move(bool open, uint32_t ms)
{
    if (KZ_MAY < MAY_SHUTTER) return;
    PIN_SET(3, 4, !open);
    PIN_SET(3, 5, open);
    shutter.opens = open;
    shutter.motor = MOTOR_WAITS;
    shutter.since = ms;
}

// Both curtains go, whoever held them.
static void shutter_release(void)
{
    if (KZ_MAY < MAY_SHUTTER) return;
    for (unsigned pin = 0; pin < 2; pin++) {
        PIN_SET(7, pin, 0);
        PIN_USE(7, pin, PIN_PLAIN);
    }
}

// Nothing of it may stay on, whatever was going on.
static void shutter_rest(void)
{
    if (KZ_MAY < MAY_SHUTTER) return;
    motor_set(false, false);
    PIN_SET(3, 7, 0);
    shutter_release();
    PIN_SET(7, 5, 0);
    shutter.motor = MOTOR_OFF;
}

// The motor's steps. The place where it has to stop is watched without a pause.
static void shutter_step(struct clock *c, uint32_t ms)
{
    uint32_t waited = ms - shutter.since;
    if (shutter.motor == MOTOR_WAITS && waited > SHUTTER_POWER_MS) {
        PIN_SET(3, 7, 1);
        shutter.motor = MOTOR_POWERED;
        shutter.since = tick(c);
    } else if (shutter.motor == MOTOR_POWERED && waited >= SHUTTER_SUPPLY_MS) {
        PIN_SET(3, 4, 1);
        PIN_SET(3, 5, 1);
        motor_set(true, false);
        shutter.motor = MOTOR_RUNS;
        shutter.since = tick(c);
    } else if (shutter.motor == MOTOR_RUNS && (SHUTTER_IS_OPEN == shutter.opens || waited >= (shutter.opens ? 35u : 12u))) {
        while (SHUTTER_IS_OPEN != shutter.opens && tick(c) - shutter.since < SHUTTER_MOST_MS) {}
        motor_set(true, true);
        shutter.broken |= SHUTTER_IS_OPEN != shutter.opens;
        shutter.motor = MOTOR_BRAKES;
        shutter.since = tick(c);
    } else if (shutter.motor == MOTOR_BRAKES && waited > 2) {
        PIN_SET(3, 7, 0);
        if (waited >= SHUTTER_BRAKE_MS) {
            motor_set(false, false);
            shutter.motor = MOTOR_OFF;
        }
    }
}

// Hold both curtains, first by hand and then by the timing outputs, which have to be on by then.
static void shutter_hold(bool by_hand)
{
    if (KZ_MAY < MAY_SHUTTER) return;
    for (unsigned pin = 0; pin < 2; pin++) {
        if (by_hand) PIN_SET(7, pin, 1);
        PIN_USE(7, pin, by_hand ? PIN_PLAIN : PIN_SPECIAL);
    }
    barrier();
}

// The flash contact, once the first curtain is across.
static void shutter_flash(uint32_t ms)
{
    if (!shutter.flashing && !shutter.flash && !SHUTTER_IS_HELD) {
        PIN_SET(7, 5, 1);
        shutter.flashing = true;
        shutter.flash = ms;
    } else if (shutter.flashing && ms - shutter.flash >= FLASH_MS) {
        PIN_SET(7, 5, 0);
        PIN_USE(7, 5, PIN_SPECIAL);
        shutter.flashing = false;
    }
}
