/* Kaizen's look in the photo that Fuji's software takes. The photo engine colors with the same
 * matrix, tone curve and chroma as the live picture, at other registers. Fuji packs them into RAM
 * for every photo and then copies them to the engine: that copy takes a detour through photo_look,
 * which puts the look into them first. Only from the shutter until Kaizen is back. RAW data stays
 * as it is. For a dynamic range of 200 or 400 % Fuji's RAW data is one or two stops darker, and the
 * engine lifts it by level, here as much as in the live picture. */
#define PHOTO_COPY_WORD 0xe92d4830u                     /* "push {r4, r5, fp, lr}" at 0x10e3658 */
#define PHOTO_COPY REG(0x410e3658u)
#define PHOTO_LIGHT ((volatile uint32_t *)0x15452cc)    /* from register 0xfff44100 */
#define PHOTO_COLOR ((volatile uint32_t *)0x154630c)    /* 0x3c: from 0xfff44300 */
#define PHOTO_CHROMA ((volatile uint32_t *)0x1546290)   /* from 0xfff44500 */

#define PHOTO_RANGE REG(0xcdb750)                       /* 1 to 3 for 100, 200 and 400 %, of this photo */

static unsigned photo_slot;

/* In Fuji's task, before the copy. The bits say which parts are new. */
__attribute__((used)) void photo_look(uint32_t parts)
{
    const struct look *k = &looks[photo_slot];
    const uint32_t *curve = k->words + LOOK_MATRIX, *chroma = curve + LOOK_CURVE;
    if (parts & 0x100) {                                /* light by level */
        uint32_t stops = PHOTO_RANGE - 1;
        for (int i = 0; i < LOOK_LIFT; i++) PHOTO_LIGHT[2 + i] = look_lifts[stops < LOOK_RANGES ? stops : 0][i];
    }
    if (parts & 2) {
        volatile uint32_t *to = PHOTO_COLOR + 0x3c / 4;
        to[0] = 0x101;                                  /* matrix and one curve */
        for (int row = 0; row < 3; row++) {             /* with the warmth, on Fuji's white balance */
            const int16_t *m = k->light + 3 * row;
            to[1 + 2 * row] = (m[0] & 0x1fff) | (uint32_t)(m[1] & 0x1fff) << 16;
            to[2 + 2 * row] = m[2] & 0x1fff;
        }
        to[7] = 0x65554322;
        to[8] = 6;
        for (int i = 0; i < LOOK_CURVE; i++) to[9 + i] = curve[i];
        STATE->photos++;
    }
    if (parts & 0x20) {
        PHOTO_CHROMA[0] &= ~(1u << 12);                 /* no film's own change of single hues */
        for (int i = 0; i < LOOK_CHROMA; i++) PHOTO_CHROMA[0x24 / 4 + i] = chroma[i];
        PHOTO_CHROMA[0x4c / 4] = 0;                     /* nor its toning */
        PHOTO_CHROMA[0x60 / 4] = 0xe6c87840;
        for (int i = 0; i < 5; i++) PHOTO_CHROMA[0x64 / 4 + i] = 254 << 16;
    }
}

void photo_detour(void);
__asm__(".pushsection .text.photo,\"ax\",%progbits\n.balign 4\n"
        "photo_detour:\n"
        "   push {r0, r1, r2, r3, ip, lr}\n"
        "   bl photo_look\n"
        "   pop {r0, r1, r2, r3, ip, lr}\n"
        "   push {r4, r5, fp, lr}\n"
        "   ldr pc, =0x10e365c\n"
        ".ltorg\n.popsection\n");

/* With both cores stopped: core 1 empties its instruction cache on the way there. */
static void photo_begin(unsigned slot)
{
    photo_slot = slot;
    if (PHOTO_COPY == PHOTO_COPY_WORD)
        fuji_code(&PHOTO_COPY, FUJI_BRANCH(photo_detour, 0x10e3658));
}
static bool photo_waits(void) { return PHOTO_COPY == FUJI_BRANCH(photo_detour, 0x10e3658); }
static void photo_end(void)
{
    if (photo_waits())
        fuji_code(&PHOTO_COPY, PHOTO_COPY_WORD);
}
