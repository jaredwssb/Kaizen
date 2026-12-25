/* What Kaizen asks of Fuji's running software. Its own task there, which owns the camera while
 * Kaizen runs. ISO, burst and self-timer as they were chosen in Kaizen, and the look's dynamic range and
 * Auto ISO, left the way Fuji's menu does, so photos get them and the camera keeps them: that needs Fuji's UI task, whose loop takes one
 * detour through fuji_detour between two events. And whether a photo is done. */
#define FUJI_KERNEL ((void *volatile *const *)0xcde880)         /* its calls, for each core */
enum { FUJI_TASKS = 0x70, FUJI_TASKS_END = 0x79 };              /* Fuji uses the ones below */
#define FUJI_LOOP_WORD 0xeaffff23u
#define FUJI_LOOP REG(0x40f9ecf4u)                      /* "b 0xf9e988", after an event is handled */
enum { FUJI_SET_LCD = 52, FUJI_SET_QUALITY = 398, FUJI_SET_ISO = 0x1d7, FUJI_SET_TIMER = 0x1d2, FUJI_SET_ONE = 0x267, FUJI_SET_BURST = 0x265, FUJI_SET_PACE = 0x2f5,
       FUJI_SET_RANGE = 0x1a2, /* and of Auto ISO: */ FUJI_SET_LEAST = 0x1e0, FUJI_SET_MOST = 0x1ed, FUJI_SET_SLOWEST = 0x1fa };
enum { FUJI_ISO_200 = 10 /* thirds of a stop */, FUJI_SLOWEST = 5 /* 1/60 s, of 0 for 1/4 to 14 for 1/500 s */,
       FUJI_CONTINUOUS = 17 /* a key that turns it on at any place, not only in Fuji's own menu */, FUJI_FASTEST = 3 /* 7 pictures a second. 0 is for 3 */ };
enum fuji_give { FUJI_NOTHING, FUJI_WAITING, FUJI_WORKING, FUJI_GIVEN, FUJI_WITHDRAWN, FUJI_UNKNOWN_CODE };

static struct {
    volatile uint32_t state;
    uint32_t home, core;                                /* which core it was given on, and taken on */
    uint32_t count, setting[10], code[10];
    uint32_t task;
    bool light;                                         /* the recorder has to hear of something for the photo */
} fuji;
#define FUJI_MODE REG(0xcd46dc)                         /* 3: shooting. Read as this task does, cached */
#define FUJI_RECORD_MODE REG(0xcbf104)
#define FUJI_NEXT_MODE REG(0xcd46e8)
#define FUJI_MENU REG(0xca7e28)
#define FUJI_CHANGING REG(0xcd4b18)
#define FUJI_ALERT REG(0xcd3f40)
#define FUJI_STEP (*(volatile uint16_t *)0x1601ee8)     /* of the way through half-press and photo */
#define FUJI_STAGE REG(0xcd5b90)                        /* of a photo; also while the self-timer runs */
#define FUJI_REQUESTS ((volatile uint32_t *)0xcd3e70)   /* two sets of 64 bits; full press to live picture */
#define FUJI_FILES ((volatile uint32_t *)0xc6ed6c)      /* 16: open files, from the request to the close */
#define FUJI_CARD REG(0xc7d388)                         /* its task is at work */
enum { FUJI_QUIET_MS = 300 };

/* Is Fuji showing the live picture and doing nothing else? */
static bool fuji_quiet(void)
{
    uint32_t busy = FUJI_NEXT_MODE | FUJI_MENU | FUJI_CHANGING | FUJI_ALERT | FUJI_STEP | FUJI_STAGE |
                    FUJI_CARD;
    for (int i = 0; i < 4; i++) busy |= FUJI_REQUESTS[i];
    for (int i = 0; i < 16; i++) busy |= FUJI_FILES[i];
    int trouble = exposure_trouble();                   /* what is only unknown to Kaizen does not pass */
    return FUJI_MODE == 3 && !busy && !(ui_buttons() & 0x0c) && (!trouble || trouble > 3);
}

/* Nor in the middle of measuring the light? What was begun before Kaizen would be finished after it,
 * and the next half-press would take that old result. Between two frames nothing is under way: four
 * parts of its recorder rest, and the frame that exposure_tell will change is complete. Nor has the news
 * of a frame just come: for 0.1 ms they rest although their next work is there. */
#define FUJI_AT(n) (((const volatile uint16_t *)0x1619400)[n])
#define FUJI_FRAME_DONE REG(0x17d966c)
#define FUJI_NEWS REG(0x1654e4c)
static bool fuji_measured(void)
{
    return FUJI_AT(13) == 2 && FUJI_AT(14) == 1 && FUJI_AT(24) == 1 && FUJI_AT(29) == 1 && FUJI_FRAME_DONE == 2 &&
           FUJI_NEWS != 0x3f00;
}

static uint32_t fuji_core(void)
{
    uint32_t core;
    __asm__ volatile("mrc p14, 0, %0, c2, c0, 0" : "=r"(core));
    return core;
}

#define FUJI_BRANCH(to, at) (0xea000000u | (((uint32_t)(to) - (at) - 8) >> 2 & 0xffffff))

static void fuji_code(volatile uint32_t *at, uint32_t word)     /* for core 0, where both detours are */
{
    *at = word;
    barrier();
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n mcr p15, 0, %0, c7, c5, 6\n dsb\n isb" :: "r"(0) : "memory");
}

void fuji_detour(void);
__asm__(".pushsection .text.fuji,\"ax\",%progbits\n.balign 4\n"
        "fuji_detour:\n"
        "   push {r0-r3, ip, lr}\n"
        "   bl fuji_visit\n"
        "   pop {r0-r3, ip, lr}\n"
        "   ldr pc, =0xf9e988\n"
        ".ltorg\n.popsection\n");

/* Fuji has three Auto ISOs. Kaizen's Auto is the last one that was used, and gets what the look
 * says. This is what they are now. On a core that Fuji's UI task runs on too. */
static uint32_t fuji_auto = 28;                         /* its key in Fuji's menu, 28 to 30 */
static uint32_t fuji_least, fuji_most, fuji_slowest, fuji_range;

static void fuji_ask(void)
{
    uint32_t (*of_auto)(uint32_t, uint32_t), mode = FUJI_RECORD_MODE;
    uint32_t key = ((uint32_t (*)(uint32_t))0x911814)(mode);
    if (key - 28 < 3) fuji_auto = key;
    of_auto = (void *)0x911200, fuji_least = of_auto(mode, fuji_auto - 28);
    of_auto = (void *)0x9112a8, fuji_most = of_auto(mode, fuji_auto - 28);
    of_auto = (void *)0x911350, fuji_slowest = of_auto(mode, fuji_auto - 28);
    fuji_range = ((uint32_t (*)(uint32_t))0x9113f8)(mode);
}

static uint32_t fuji_key(uint32_t setting, uint32_t code)
{
    if (setting == FUJI_SET_QUALITY || setting == FUJI_SET_LCD || setting == FUJI_SET_ONE || setting == FUJI_SET_BURST) return code;    /* these are keys already */
    if (setting == FUJI_SET_ISO && !code) return fuji_auto;
    return ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))0x8a1790)(setting, code, 3, 0);
}

static void fuji_apply(void)
{
    void (*apply)(uint32_t, uint32_t) = (void (*)(uint32_t, uint32_t))0x10978e4;
    void (*use)(void) = (void (*)(void))0x105caf8;      /* tell the recorder */

    fuji.state = FUJI_WORKING;
    fuji.core = fuji_core();
#ifdef KZ_XE2_EMULATOR
    store_return();
#endif
    for (uint32_t i = 0; i < fuji.count; i++)
        apply(fuji.setting[i], fuji_key(fuji.setting[i], fuji.code[i]));
    use();
    fuji.state = FUJI_GIVEN;
}

/* Send Fuji's UI task through the detour. On core 0, with nothing else running. */
static void fuji_send(void)
{
    fuji_code(&FUJI_LOOP, FUJI_BRANCH(fuji_detour, 0xf9ecf4));
}

__attribute__((used)) void fuji_visit(void)
{
    fuji_code(&FUJI_LOOP, FUJI_LOOP_WORD);
    if (fuji.state == FUJI_WAITING)
        fuji_apply();
}

static void fuji_want(uint32_t setting, uint32_t code)
{
    fuji.setting[fuji.count] = setting;
    fuji.code[fuji.count++] = code;
}

/* With Fuji paused. Only what differs from Fuji's choice, which can be finer than Kaizen's. */
static void fuji_leave(const struct ui *u)
{
    static const uint8_t isos[KZ_ISO_COUNT] = { 0, 10, 13, 16, 19, 22, 25 }, timers[KZ_DRIVE_COUNT] = { 0, 0, 2, 1 };
    uint32_t iso = u->menu.committed[KZ_ISO], drive = u->menu.committed[KZ_DRIVE];
    const struct look *look = &looks[u->menu.committed[KZ_LOOK]];
    fuji.state = FUJI_NOTHING;
    fuji.count = 0;
    fuji.home = fuji_core();
    if (iso != u->iso && iso < KZ_ISO_COUNT) fuji_want(FUJI_SET_ISO, isos[iso]);
    if (!iso) {                                         /* now that Auto is in use, if it was not */
        if (fuji_least != FUJI_ISO_200 + 3u * look->iso[0]) fuji_want(FUJI_SET_LEAST, FUJI_ISO_200 + 3u * look->iso[0]);
        if (fuji_most != look->iso[1]) fuji_want(FUJI_SET_MOST, look->iso[1]);
        if (fuji_slowest != FUJI_SLOWEST) fuji_want(FUJI_SET_SLOWEST, FUJI_SLOWEST);
    }
    /* Fuji remembers this one, and uses less of it with an ISO that is too low, as ui_stops does. */
    if (fuji_range != look->stops + 1u) fuji_want(FUJI_SET_RANGE, look->stops + 1u);
#ifdef KZ_XE2_EMULATOR
    if (u->views.kept.files != u->files) {
        // UI_SETP_QUALITY takes a menu key directly. Preserve the JPEG quality.
        static uint32_t normal;
        // RAW alone has no JPEG quality. Remember the last JPEG selection.
        if (u->files != 1) normal = REG(0x40cbf164u) == 0;
        fuji_want(FUJI_SET_QUALITY, u->views.kept.files == 1 ? 4 : (u->views.kept.files == 2 ? 2 : 0) + normal);
    }
#endif
    if (drive != u->drive && drive < KZ_DRIVE_COUNT) {
        if (timers[drive] != FUJI_TIMER) fuji_want(FUJI_SET_TIMER, timers[drive]);
        if (drive == KZ_BURST) {
            fuji_want(FUJI_SET_BURST, FUJI_CONTINUOUS);
            fuji_want(FUJI_SET_PACE, FUJI_FASTEST);
        } else if (FUJI_DRIVE) fuji_want(FUJI_SET_ONE, 0);
    }
    fuji.light = fuji.count;
#ifdef KZ_XE2_EMULATOR
    if (u->views.kept.brightness != u->brightness) fuji_want(FUJI_SET_LCD, 5u + (uint32_t)u->views.kept.brightness);
#endif
    bool wanted = fuji.count;
#ifdef KZ_XE2_EMULATOR
    wanted |= STORE->changed;
#endif
    if (!wanted)
        return;
    if (FUJI_LOOP != FUJI_LOOP_WORD) {
        fuji.state = FUJI_UNKNOWN_CODE;
        return;
    }
    fuji.state = FUJI_WAITING;
    fuji_send();
}

static void fuji_delay(uint32_t ticks)                  /* of 10 ms */
{
    ((void (*)(uint32_t))0x9cf9e0)(ticks);
}

/* With Fuji running: until its UI task has been there, or without it after 2 s. The detour never
 * outlives this, so the next Kaizen can load over it. */
static void fuji_wait(void)
{
    void (*event)(uint32_t, uint32_t) = (void (*)(uint32_t, uint32_t))0x8fa2b0;
    uint32_t cpsr;
    if (fuji.state == FUJI_WAITING)
        event(0, 0);                                    /* none: the task only goes round its loop */
    for (int i = 0; i < 200 && fuji.state == FUJI_WAITING; i++) fuji_delay(1);
    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(cpsr) :: "memory");
    if (fuji.state == FUJI_WAITING) {
        fuji_code(&FUJI_LOOP, FUJI_LOOP_WORD);
        fuji.state = FUJI_WITHDRAWN;
    }
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
    while (fuji.state == FUJI_WORKING) fuji_delay(1);
}

#ifdef KZ_XE2_EMULATOR
/* Fuji's recorder ignores a new ISO that comes during a half-press, and nobody tells it again. So
 * the shutter button's two interrupts wait until the ISO is there, 15 to 80 ms in the emulator, and
 * with it the dynamic range, all of Auto and the kind of file. A press stays latched meanwhile. Only the emulator's
 * interrupt controller has been tried.
 * They also wait until Fuji knows what Kaizen has written to the card. */
#define SHUTTER_LINES (1u << 10 | 1u << 11)
#define LINES_ON REG(0xfffb3080)
#define LINES_OFF REG(0xfffb30a0)
#define SETTINGS(o) REG(0xcbf104 + (o))         /* as this core sees them */
#define RECORDER(o) REG(0x15fc480 + (o))        /* its copy */
#define RECORDER_ISO REG(0xcdb6ec)
#define RECORDER_RANGE REG(0xcdb750)
static uint32_t fuji_held;              /* the lines */
static uint32_t fuji_mode;              /* what it was */
static bool fuji_dialed;                /* and it will change */
enum { FUJI_ON_A = 35, FUJI_OFF_A = 36 };               /* the mode, with a lens that has no contacts */

static bool fuji_told(void)
{
    enum { DRIVE = 0x10, PACE = 0x634, FINE = 0x60, FILES = 0x6c, ISO = 0x88, RANGE = 0x90, SLOWEST = 0xb4, LEAST = 0x678 };
    return RECORDER(DRIVE) == SETTINGS(DRIVE) && RECORDER(PACE) == SETTINGS(PACE) && RECORDER(FINE) == SETTINGS(FINE) && RECORDER(FILES) == SETTINGS(FILES) && RECORDER(ISO) == SETTINGS(ISO) && RECORDER(RANGE) == SETTINGS(RANGE) && RECORDER_ISO == SETTINGS(ISO) &&
           RECORDER(SLOWEST) == SETTINGS(SLOWEST) && RECORDER(LEAST) == SETTINGS(LEAST) && RECORDER_RANGE == SETTINGS(RANGE);
}

static void fuji_hold_shutter(const struct ui *u)       /* with Fuji paused, after fuji_leave() */
{
    fuji_mode = FUJI_RECORD_MODE;
    fuji_dialed = fuji_mode == (u->dials.speed == KZ_SPEED_A ? FUJI_OFF_A : FUJI_ON_A);
    fuji_held = STORE->changed || fuji_dialed || (fuji.state == FUJI_WAITING && fuji.light) ? LINES_ON & SHUTTER_LINES : 0;
    if (fuji_held) LINES_OFF = fuji_held;
}
static void fuji_free_shutter(void)     /* with Fuji running, after fuji_wait() */
{
    if (!fuji_held) return;
    for (int i = 0; i < 40 && fuji_dialed; i++) {
        fuji_dialed = FUJI_RECORD_MODE == fuji_mode || RECORDER(0) != SETTINGS(0) || FUJI_REQUESTS[2];
        if (fuji_dialed) fuji_delay(1);
    }
    for (int i = 0; i < 20 && fuji.state == FUJI_GIVEN && !fuji_told(); i++) fuji_delay(1);
    LINES_ON = fuji_held;
    fuji_held = 0;
}
#endif

/* The photo is done, for FUJI_QUIET_MS. False: the host wants Kaizen gone for good. */
static bool fuji_wait_quiet(void)
{
#ifdef KZ_XE2_EMULATOR
    // 4.11 on the virtual board counts the initial display tick as a
    // second. Correct only the observed initial value, once per handoff.
    bool counted = false;
#endif
    for (uint32_t busy_at = TICKS_CORE0; STATE->stay;) {
        fuji_delay(2);
#ifdef KZ_XE2_EMULATOR
        if (!counted && FUJI_STAGE == 14) {
            uint32_t seconds = FUJI_TIMER == 1 ? 10 : FUJI_TIMER == 2 ? 2 : 0;
            volatile uint32_t *remaining = (volatile uint32_t *)0xcd5b68;
            if (seconds && *remaining == seconds + 1) {
                *remaining = seconds;
                counted = true;
            }
        }
#endif
        if (!fuji_quiet())
            busy_at = TICKS_CORE0;
        else if (TICKS_CORE0 - busy_at >= FUJI_QUIET_MS)
            return true;
    }
    return false;
}

/* A task on core 0 in a slot Fuji leaves empty, at the priority of its workers. */
static bool fuji_task(void (*run)(void), uint32_t *stack, uint32_t bytes)
{
    struct { uint32_t kind; uint32_t argument; void (*run)(void); uint32_t priority, bytes; uint32_t *stack; }
        task = { 2, 0, run, 2, bytes, stack };
    void *volatile *const *kernel = FUJI_KERNEL;
    int (*create)(uint32_t, const void *) = (int (*)(uint32_t, const void *))kernel[0][0];
    int (*here)(void) = (int (*)(void))kernel[0][0x1618 / 4];
    for (uint32_t id = FUJI_TASKS; id < FUJI_TASKS_END; id++)
        if (!create(0x10000 | id, &task)) {
            fuji.task = 0x10000 | id;
            return !((int (*)(uint32_t))kernel[here()][0xc / 4])(fuji.task);
        }
    return false;
}

/* The end of that task: its slot is empty again. The order is Fuji's own. */
static void fuji_task_end(uint32_t phase)
{
    void *volatile *kernel = FUJI_KERNEL[0];
    ((void (*)(uint32_t))kernel[0x84 / 4])(fuji.task);
    ((void (*)(void))kernel[0x164 / 4])();              /* no other task from here */
    STATE->phase = phase;
    ((void (*)(uint32_t, uint32_t))kernel[4 / 4])(fuji.task, 0);
    ((void (*)(void))kernel[0x14 / 4])();
}
