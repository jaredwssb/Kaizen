/* Kaizen resident on an X-E2 4.11: takes both cores and the USB connection from Fuji's running
 * software and keeps them until someone presses the shutter or Fn2, the host says leave or falls
 * silent, or the cable goes. Fuji then carries on. RAM only. Build: build.py --linked=0x398000 */
#ifndef KZ_XE2_EMULATOR
#define KZ_FUJI_CAPTURE  // Fuji owns the JPEG in the USB-only build.
#endif
#include "link.h"
#include "exposure.h"
#include "ui.h"

enum { KZ_HELLO = 0x4b5a0000, KZ_LEAVE = 0x4b5a0001,        /* query tags */
       KZ_PRESS = 0x4b5a0100 };      /* + enum kz_control: as if by hand */
enum kz_phase { KZ_OFF, KZ_WAITING, KZ_RUNNING, KZ_GONE, KZ_REFUSED, KZ_AWAY /* until the photo is taken */ };
enum kz_reason { KZ_ASKED = 1, KZ_SILENT, KZ_UNPLUGGED, KZ_BUTTON, KZ_SHUTTER };

/* At a fixed place, uncached: the host reads it in every phase, through Fuji or Kaizen. */
struct kz_state {
    uint32_t magic, silence_ms, per_ms, go;                 /* in */
    uint32_t phase, reason, second, ms, commands, crashes;  /* out */
    uint32_t loops, worst_loop_us, core1_ms, packets_in, sent, stalls;
    uint32_t usb_before[8], usb_after[8];
    struct { uint32_t r[13], pc, cpsr, status, address, kind; } crash;
    uint32_t ui, menu, selected, committed, steps, presses, worst_draw, unrestored;
    /* off: too bright by so many 256ths of a stop. The gain is 4095 / rest, the time lines * 21.4 us */
    uint32_t luma, off, rest, changes, lines, look;
    uint32_t row, iso, iso_kept, drive, drive_kept, speed, compensation;
    uint32_t given, given_away;     /* enum fuji_give: ISO and drive to Fuji's settings; on another core */
    uint32_t stay;                  /* in: come back after a photo */
    uint32_t returns, trouble;              /* times it came back; exposure_trouble() */
    uint32_t photos;                        /* that got Kaizen's look */
    uint32_t times;                         /* the light the live picture shows of the sensor's, 512 is 1 */
    uint32_t white;                         /* its gains: red, and blue in the upper half. Green has 302 */
};
#define STATE ((volatile struct kz_state *)0x40395000u)
#define CRASH 0x40395080u
#define STACK_TOP 0x3f8000  /* grows down from SENSOR_LIST, see the link check in build.py */
#ifdef KZ_XE2_COLD
enum { KZ_ALONE = 1 };              /* started by itself: nobody to give the camera back to, no USB */
#else
enum { KZ_ALONE = 0 };
#endif
#include "fuji.h"
#include "photo.h"
#define VECTOR(n) REG(0x20u + 4 * (n))      /* 1 undefined, 2 SVC, 3 prefetch abort, 4 data abort */

static struct link usb;
static struct ui ui;
static struct exposure exposure;
static uint8_t kept_look;           /* across a photo */
extern uint32_t __bss_start[], __bss_end[];

void *memcpy(void *to, const void *from, size_t n)
{
    uint8_t *d = to; const uint8_t *s = from;
    while (n--) *d++ = *s++;
    return to;
}
void *memset(void *to, int v, size_t n)
{
    uint8_t *d = to;
    while (n--) *d++ = (uint8_t)v;
    return to;
}
void __aeabi_memclr(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memclr4(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memclr8(void *to, size_t n) { memset(to, 0, n); }
void __aeabi_memcpy(void *to, const void *from, size_t n) { memcpy(to, from, n); }
void __aeabi_memcpy8(void *to, const void *from, size_t n) { memcpy(to, from, n); }
void __aeabi_memcpy4(void *to, const void *from, size_t n) { memcpy(to, from, n); }

/* Run fn on Kaizen's own stack. A crash comes back here too, with the stack emptied. */
void kz_on_own_stack(void);
void kz_undefined(void), kz_svc(void), kz_prefetch_abort(void), kz_data_abort(void);
#define STR2(x) #x
#define STR(x) STR2(x)
#define CRASHED(name, back, kind) \
    name ":\n" \
    "   movw sp, #:lower16:" STR(CRASH_AT) "\n   movt sp, #:upper16:" STR(CRASH_AT) "\n" \
    "   stm sp, {r0-r12}\n" \
    "   sub r0, lr, #" back "\n   str r0, [sp, #52]\n" \
    "   mrs r0, spsr\n   str r0, [sp, #56]\n" \
    "   mov r1, #" kind "\n   b kz_crashed\n"
#define CRASH_AT 0x40395080
#ifdef KZ_XE2_COLD                              /* the vectors are for both cores then */
#define CORE_1_STOPS "   mrc p14, 0, r0, c2, c0, 0\n   movw r2, #0x4003\n   cmp r0, r2\n9: bne 9b\n"
#else
#define CORE_1_STOPS
#endif
_Static_assert(CRASH_AT == CRASH && offsetof(struct kz_state, crash) == 0x80, "crash record");
__asm__(".pushsection .text.crash,\"ax\",%progbits\n.balign 4\n"
        CRASHED("kz_undefined", "4", "1")
        CRASHED("kz_svc", "4", "2")
        CRASHED("kz_prefetch_abort", "4", "3")
        CRASHED("kz_data_abort", "8", "4")
        "kz_crashed:\n"
        "   str r1, [sp, #68]\n"
        "   mrc p15, 0, r0, c5, c0, 0\n   str r0, [sp, #60]\n"
        "   mrc p15, 0, r0, c6, c0, 0\n   str r0, [sp, #64]\n"
        CORE_1_STOPS
        "   cpsid if, #0x13\n"
        "   ldr sp, =" STR(STACK_TOP) "\n"
        "   bl kz_recover\n"
        "   b 1f\n"
        "kz_on_own_stack:\n"
        "   push {r4-r11, lr}\n"
        "   ldr r0, =kz_home\n   str sp, [r0]\n"
        "   ldr sp, =" STR(STACK_TOP) "\n"
        "   bl kz_loop\n"
        "1: ldr r0, =kz_home\n   ldr sp, [r0]\n"
        "   pop {r4-r11, pc}\n"
        ".ltorg\n.popsection\n");
uint32_t kz_home;
static struct clock now;
static uint32_t heard;      /* when the host last said something */

static uint32_t word(const uint8_t *b) { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }
static void put(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> 8 * i); }

/* Aligned words where possible: registers want them. */
static void copy(uint32_t to, uint32_t from, uint32_t n)
{
    if (!((to | from | n) & 3))
        for (; n; n -= 4, to += 4, from += 4) REG(to) = REG(from);
    else
        for (; n; n--, to++, from++) *(volatile uint8_t *)to = *(volatile uint8_t *)from;
}

static void link_send_copy(struct link *l, uint32_t from, uint32_t bytes)
{
    l->copying = true;
    copy((uint32_t)LINK_OUT(l), from, bytes);
    l->copying = false;
    link_send(l, (uint32_t)l->out, bytes);
}

/* Fuji's debug commands, in its own format. Returns true to leave. */
static bool command(struct link *l)
{
    uint8_t *in = l->in, *out = LINK_OUT(l);
    uint32_t code = word(in), size = l->want, function = word(in + 16);
    uint32_t address = word(in + 28), length = word(in + 32), reply = 20;
    bool leave = false;

    l->busy = true;
    l->commands++;
    for (uint32_t i = 0; i < 9; i++) put(out + 4 * i, i == 1 ? 1 : 0);      /* refused, unless ... */
    put(out, code);
    put(out + 16, function);
    if (code == 0x200001 && (function == 2 || function == 3) && size >= 36) {
        for (int i = 20; i < 36; i++) out[i] = in[i];
        reply = 36;
        if (function == 2 && length <= LINK_ADVERTISED) {
            copy((uint32_t)(out + 36), address, length);
            put(out + 4, 0);
            reply += length;
        } else if (function == 3 && size == 36 + length) {
            copy(address, (uint32_t)(in + 36), length);
            put(out + 4, 0);
        }
    } else if (code == 0x450006 && size >= 32) {
        reply = 32;
        if (function - KZ_PRESS < 0x100 && STATE->ui) {
            ui.remote = (enum kz_control)(function - KZ_PRESS);
            put(out + 4, 0);
        } else if (function == KZ_HELLO || function == KZ_LEAVE) {
            put(out + 4, 0);
            put(out + 16, KZ_HELLO);
            put(out + 20, now.ms);
            leave = function == KZ_LEAVE;
        } else {        /* the call run.py arranged by replacing the callback */
            uint32_t slot = (REG(0x41657f3c) & 0x3fffffff) + 12;
            uint32_t (*call)(uint32_t) = (uint32_t (*)(uint32_t))REG(slot);
            uint32_t status = (uint32_t)call == 0x1106a00 ? 1 : call(function) & 0xff;
            put(out + 4, status != 0);
            put(out + 8, status ? 0xffff : 0);
        }
    }
    l->busy = false;
    link_reply(l, reply);
    return leave;
}

static void publish(void)
{
    STATE->ms = now.ms;
    STATE->commands = usb.commands;
    STATE->packets_in = usb.packets_in;
    STATE->sent = usb.sent;
    STATE->stalls = usb.stalls;
    STATE->menu = ui.menu.mode;
    STATE->selected = ui.menu.selected[KZ_LOOK];
    STATE->committed = ui.menu.committed[KZ_LOOK];
    STATE->steps = ui.steps;
    STATE->presses = ui.presses;
    STATE->luma = exposure.luma;
    STATE->off = (uint32_t)exposure.off;
    STATE->rest = exposure.rest;
    STATE->changes = exposure.changes;
    STATE->lines = exposure.lines;
    STATE->look = ui.look.on ? 1u + ui.look.shown : 0;
    STATE->times = exposure.shown;
    STATE->white = ui.look.red | ui.look.blue << 16;
    STATE->row = ui.menu.row;
    STATE->iso = ui.menu.selected[KZ_ISO];
    STATE->iso_kept = ui.menu.committed[KZ_ISO];
    STATE->drive = ui.menu.selected[KZ_DRIVE];
    STATE->drive_kept = ui.menu.committed[KZ_DRIVE];
    STATE->speed = ui.dials.speed;
    STATE->compensation = (uint32_t)(int32_t)ui.dials.compensation;
}

static uint32_t since(uint32_t ms, uint32_t part)
{
    tick(&now);
    return (now.ms - ms) * now.per_ms + now.part - part;
}

#ifdef KZ_XE2_EMULATOR
/* The camera goes on showing frames without software. The emulated output waits after each one. */
static void picture_seen(uint32_t ms)
{
    static uint32_t last;
    if (ms - last < 5)
        return;
    last = ms;
    for (uint32_t bank = 0xfff12000; bank <= 0xfff13000; bank += 0x1000)
        if (REG(bank) == 0x10001) REG(bank + 0xd4) = 1;
}

/* Give Fuji no old picture. Its interrupt handler forgets the line only when it is done, so a new
 * picture that came while it saw to an old one would be lost, and the emulated output would then
 * wait forever. The line goes first: a picture between the two only makes Fuji look once more. */
static void picture_fresh(void)
{
    for (uint32_t core = 0xfffb3000; core <= 0xfffb4000; core += 0x1000)
        REG(core + 0x124) = 3u << (0x2c - 32);
    barrier();
    for (uint32_t bank = 0xfff12000; bank <= 0xfff13000; bank += 0x1000)
        if (REG(bank) == 0x10001) REG(bank + 0xd4) = 1;
}
#endif

#ifdef KZ_XE2_COLD
static void cold_step(struct ui *u), cold_watch(struct ui *u);
static void finder_step(struct ui *u, struct exposure *e, uint32_t ms);
static void lens_step(struct ui *u, struct exposure *e, uint32_t ms);
static void cold_rest(const struct ui *u);
#ifdef KZ_PRISM
static void prism_step(struct ui *u, const struct exposure *e, uint32_t ms);
#endif
#endif

__attribute__((used)) void kz_loop(void)
{
    enum kz_reason why = 0;     /* to leave, once the buttons are up and the host has its answer */
    uint32_t since_ms = 0;
    for (;;) {
        uint32_t began = tick(&now), part = now.part;
        enum link_event event = KZ_ALONE ? LINK_NOTHING : link_poll(&usb);
        if (event != LINK_NOTHING)
            heard = began;
        if (event == LINK_GOT_COMMAND && command(&usb) && !why) {
            why = KZ_ASKED;
            since_ms = began;
        }
#ifdef KZ_XE2_EMULATOR
        picture_seen(tick(&now));
#ifdef KZ_XE2_COLD
        if (STATE->ui) cold_watch(&ui);
        if (STATE->ui) finder_step(&ui, &exposure, tick(&now));
        if (STATE->ui) lens_step(&ui, &exposure, tick(&now));
        static uint32_t switched;                       /* without a screen it still has to work */
        if (STATE->ui || SWITCH_IS_ON) switched = tick(&now);
        else if (tick(&now) - switched > 50) power_drop();
#endif
        bool still_busy = STATE->ui && !why && still_step(&ui, &exposure, tick(&now));
        // A press can come between the still's look at the buttons and the UI's. The UI
        // must not take what it saw then for a steady press of its own later.
        if (still_busy) ui.candidate = ui.held = ui_buttons() & 12;
        // The short live interval between burst frames still belongs to
        // capture. A pending card write can free a slot without running the filter.
        bool shooting = STATE->ui && !why && (still.state != STILL_READY ||
                        (still.goes_on && !still.battery_end && SWITCH_IS_ON &&
                         (shot_free() >= 0 || shot_oldest(SHOT_STAGE) >= 0)));
        develop_service(STATE->per_ms, shooting, STATE->ui && !why && SWITCH_IS_ON && !still.battery_end && ui.views.view == KZ_LIVE);
        // No photo is left behind, unless the card takes more than a minute.
        if (STATE->ui && !why && still.state == STILL_READY && still_off(tick(&now)) && (!store_waits() || now.ms - still.on > 60000))
            power_off(&ui, &exposure);
#else
        const bool still_busy = false, unfinished = false;
#endif
        if (STATE->ui && !why && !still_busy) {
            uint32_t ms = tick(&now), from = now.part, took;
            if (ui_step(&ui, ms) && !KZ_ALONE) {
                why = ui.shutter ? KZ_SHUTTER : KZ_BUTTON;
                since_ms = ms;
            }
#ifdef KZ_XE2_EMULATOR
            if (!why) playback_service(&ui);
            if (ui.shutter && !KZ_ALONE) {
                why = KZ_SHUTTER;
                since_ms = tick(&now);
            }
            settings_follow(&ui);
#endif
#ifdef KZ_XE2_COLD
            cold_step(&ui);
#endif
            balance_step(&ui.look, tick(&now));
            if ((took = since(ms, from)) > STATE->worst_draw)
                STATE->worst_draw = took;
        }
        exposure.thirds = STATE->ui ? ui.dials.compensation : 0;
        exposure.curve = STATE->ui && ui.look.on ? LOOK_CURVES[ui.look.shown] : 0;
        exposure.lift = ui.look.lift;
        exposure.look = &looks[ui.look.shown];
        exposure.white[0] = ui.look.red;
        exposure.white[1] = ui.look.green;
        exposure.white[2] = ui.look.blue;
        exposure.aperture = ui.dials.aperture ? 2 * (meter_log(ui.dials.aperture) - meter_log(100)) : 0;
        exposure.least = 0;
        exposure.most = LIGHT_ANY;
        exposure.wanted = 512u << (STATE->ui && ui.look.on ? ui_stops(ui.menu.selected) : 0);
        if (STATE->ui)
            ui_light(&ui, &exposure.least, &exposure.most);
        if (!still_busy) {
            uint32_t shown = exposure.shown;
            exposure_step(&exposure, now.ms);
            if (exposure.shown != shown) look_range(&ui.look, exposure.shown);
        }
        uint32_t waited = why ? now.ms - since_ms : 0;
        if (why && ui.panel && (why == KZ_SHUTTER || !ui_buttons() || waited >= 3000))
            STATE->unrestored = ui_stop(&ui);
#ifdef KZ_XE2_EMULATOR
        // No photo is left behind. Before one by Fuji they can wait in RAM.
        bool unfinished = why != KZ_SHUTTER && store_waits() && waited < 60000;
#endif
        STATE->reason = event == LINK_LOST ? KZ_UNPLUGGED :
                        why && !unfinished && !ui.panel && (link_idle(&usb) || waited >= 3500) ? why :
                        STATE->silence_ms && began - heard >= STATE->silence_ms ? KZ_SILENT : 0;
        STATE->loops++;
        publish();
        uint32_t took = since(began, part);
        if (took > STATE->worst_loop_us) STATE->worst_loop_us = took;       /* counts; host converts */
        if (STATE->reason)
            return;
#ifdef KZ_XE2_COLD
#ifdef KZ_PRISM
        if (STATE->ui) prism_step(&ui, &exposure, tick(&now));
#endif
        cold_rest(&ui);
#endif
    }
}

/* After a crash: tell the host its command failed and carry on. */
__attribute__((used)) void kz_recover(void)
{
    uint8_t *out = LINK_OUT(&usb);
    STATE->crashes++;
#ifdef KZ_XE2_COLD
    clocks_release(0);                     /* the interrupted update will never resume */
    if (STATE->crashes > 4) power_drop();
    if (STATE->phase != KZ_RUNNING) {                   /* a start cannot go on. The lamp still says how far it came */
        shutter_rest();
        for (uint32_t left = 100000000; SWITCH_IS_ON && left; left--) {}
        power_drop();
    }
    if (STATE->crashes > 3) {
        exposure.on = false;                            /* without a last clean of the sensor */
        power_off(&ui, &exposure);
    }
    STORE->wanted = 0;                                  /* core 1 may have the card again */
    still.crashed = still.begun;
    kz_loop();
#endif
    STATE->ui = 0;              /* whatever it was, the link comes first */
    if (usb.copying) {      /* a bulk read: end it at once */
        usb.copying = false;
        link_send(&usb, 0, 0);
    }
    if (usb.busy) {
        usb.busy = false;
        for (int i = 0; i < 9; i++) put(out + 4 * i, 0);
        put(out, word(usb.in));
        put(out + 4, 2);
        put(out + 8, STATE->crashes);
        put(out + 16, word(usb.in + 16));
        link_reply(&usb, word(usb.in) == 0x450006 ? 32 : 20);
    }
    usb.want = usb.got = 0;
    kz_loop();
}

#ifndef KZ_XE2_COLD      /* it has no other software to borrow the camera from */
static void registers(volatile uint32_t *to)
{
    static const uint16_t at[8] = { 0x2c, 0x30, 0x34, 0x40, 0x44, 0x48, 0x70, 0x04 };
    for (int i = 0; i < 8; i++) to[i] = USB16(at[i]);
}

/* The stacks of undefined and abort mode, which a crash points at the crash record. Fuji uses
 * them too. Interrupts must be off. */
static void crash_stacks(uint32_t *to, const uint32_t *from)
{
    uint32_t cpsr;
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
#define MODE_STACK(mode, i) \
    if (from) \
        __asm__ volatile("cps #" #mode "\n mov sp, %1\n msr cpsr_c, %0" :: "r"(cpsr), "r"(from[i]) : "memory"); \
    else \
        __asm__ volatile("cps #" #mode "\n mov %0, sp\n msr cpsr_c, %1" : "=&r"(to[i]) : "r"(cpsr) : "memory")
    MODE_STACK(0x1b, 0);
    MODE_STACK(0x17, 1);
}

/* Have the camera once. False: Fuji was busy and has kept it. */
static bool session(bool again)
{
    uint32_t cpsr, core1, saved[5], stacks[2], tries = 0;

    if (again) {
        memset(&usb, 0, sizeof usb);
        ((void (*)(uint32_t))0x4263c)(0);
    }
    fuji_ask();
#ifdef KZ_XE2_EMULATOR
    store_meet();
#endif
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
    for (;; tries++) {
        STATE->second = stop_second(STATE->per_ms, 200);
        if (STATE->second != SECOND_OK)
            return false;
        __asm__ volatile("cpsid i" ::: "memory");
        if (link_quiet() && (!again || fuji_quiet()) && (fuji_measured() || tries > 25))
            break;
        __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");     /* let Fuji finish first */
        STATE->second = release_second(STATE->per_ms, 100);
        if (STATE->second != SECOND_OK || tries > 50)
            return false;
        fuji_delay(1);
    }
    core1 = TICKS_CORE1;
    for (int i = 1; i < 5; i++) saved[i] = VECTOR(i);
    crash_stacks(stacks, NULL);
    VECTOR(1) = (uint32_t)kz_undefined;
    VECTOR(2) = (uint32_t)kz_svc;
    VECTOR(3) = (uint32_t)kz_prefetch_abort;
    VECTOR(4) = (uint32_t)kz_data_abort;
    barrier();
    photo_end();
    link_irq(false);
    registers(STATE->usb_before);
    now = start_clock(STATE->per_ms);
    heard = 0;
    STATE->phase = KZ_RUNNING;
    STATE->returns += again;
    ui.panel = 0;
#ifdef KZ_XE2_EMULATOR
    // Fuji's calendar task was paused while we had the cores. On return
    // refresh the capture-time anchor from the battery-backed clock.
    if (again) controller_date(&now, STORE->date);
    settings_recall(STATE->per_ms);
    if (STORE->recalled == RECALL_DONE) kept_look = STORE->settings.choice[KZ_LOOK];
#endif
    STATE->ui = ui_start(&ui, &now, kept_look);
#ifdef KZ_XE2_EMULATOR
    if (STATE->ui) settings_use(&ui);
#endif
    exposure_start(&exposure);
    STATE->trouble = exposure.trouble;
    kz_on_own_stack();
#ifdef KZ_XE2_EMULATOR
    if (!develop_pause(STATE->per_ms)) STATE->unrestored |= 0x40000000;
#endif
    if (ui.panel)
        STATE->unrestored = ui_stop(&ui);
    look_stop(&ui.look);
    if (!exposure_stop(&exposure, &now))
        STATE->unrestored |= 0x80000000;
    link_leave(STATE->reason == KZ_UNPLUGGED);
    registers(STATE->usb_after);
    for (int i = 1; i < 5; i++) VECTOR(i) = saved[i];
    crash_stacks(NULL, stacks);
    STATE->core1_ms = TICKS_CORE1 - core1;
    fuji.state = FUJI_NOTHING;
    if (STATE->ui && !STATE->crashes) {
        kept_look = ui.menu.committed[KZ_LOOK];
        fuji_leave(&ui);
#ifdef KZ_XE2_EMULATOR
        fuji_hold_shutter(&ui);
#endif
        if (STATE->stay && STATE->reason == KZ_SHUTTER)
            photo_begin(kept_look);
    }
#ifdef KZ_XE2_EMULATOR
    picture_fresh();
#endif
    STATE->second = release_second(STATE->per_ms, 100);
    barrier();
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
    fuji_wait();
#ifdef KZ_XE2_EMULATOR
    store_return();                         /* if the UI task did not come */
    fuji_free_shutter();
#endif
    STATE->given = fuji.state;
    STATE->given_away = fuji.state == FUJI_GIVEN && fuji.core != fuji.home;
    return true;
}

/* Kaizen's task: the camera, and again after each photo. */
static void kz_task(void)
{
    for (int i = 0; !STATE->go; i++) {      /* the host has put everything back */
        if (i > 300)
            fuji_task_end(KZ_REFUSED);
        fuji_delay(1);
    }
    fuji_delay(10);                         /* and has its answer */
    if (!session(false))
        fuji_task_end(KZ_REFUSED);
    while (STATE->stay && STATE->reason == KZ_SHUTTER && !STATE->crashes && !second_outstanding()) {
        STATE->phase = KZ_AWAY;
        if (!fuji_wait_quiet())
            break;
        session(true);                      /* or later, if Fuji was busy after all */
    }
    while (photo_waits()) {                  /* nothing of Kaizen stays behind */
        uint32_t cpsr;
        if (stop_second(STATE->per_ms, 200) == SECOND_OK) {
            __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(cpsr) :: "memory");
            photo_end();
            __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
            release_second(STATE->per_ms, 100);
        }
        fuji_delay(1);
    }
    fuji_task_end(KZ_GONE);
}

/* Called once through run.py's callback. */
__attribute__((section(".text.entry"))) unsigned char kaizen_main(uint32_t unused)
{
    static uint32_t stack[1024] __attribute__((aligned(8)));
    (void)unused;
    if (STATE->magic != 0x4b5a4e52 || !STATE->per_ms || !PERIOD)
        return 1;
    for (uint32_t *p = __bss_start; p < __bss_end; p++) *p = 0;
    ((void (*)(uint32_t))0x4263c)(0);       /* clean the data cache: `usb.out` is used past it */
    STATE->phase = KZ_WAITING;
    return !fuji_task(kz_task, stack, sizeof stack);
}
#endif
