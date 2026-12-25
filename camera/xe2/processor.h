#ifndef KAIZEN_XE2_PROCESSOR_H
#define KAIZEN_XE2_PROCESSOR_H
// Fuji's hardware for a photo, driven without Fuji's software. One block repairs samples of the
// sensor's mosaic. The still processor makes a picture of it. The JPEG encoder gets that picture through the scaler, which
// leaves its size alone. For Review the decoder opens a JPEG and the scaler makes it smaller. The order of clocks and registers and all values are those of 4.11 for
// a photo with Fuji's normal noise reduction and sharpness, except for the
// white balance, the look and the lift for its dynamic range. Only while Fuji is stopped and has no photo of its own under way.
// Needs REG(), barrier() and the clock of machine.h, divide() of exposure.h and the looks of color.h.
#include "../media/dng.h"
#include "repair.h"

enum { PROCESSOR_IN_W = 4944, PROCESSOR_IN_H = 3296,    // the picture and what its edges need around it
       PROCESSOR_PITCH = 4944, PROCESSOR_RESTART = 4, PROCESSOR_STEPS = 6, PROCESSOR_TILE = 41,
       PROCESSOR_ROOM = 0x79ec00,                       // the most that Fuji lets a file take
       PROCESSOR_PATIENCE = 400 };                      // ms for each step
// Fuji's own place for the picture, 32 MB. It writes there only for its next photo.
#define PROCESSOR_PICTURE 0x06aa47c0u
_Static_assert(KZ_CROP_X * 2 + KZ_PHOTO_W == PROCESSOR_IN_W && KZ_CROP_Y * 2 + KZ_PHOTO_H == PROCESSOR_IN_H,
               "the still processor cuts the middle out");

#define REPAIR(at) REG(0xfff1a000u + (at))
#define REPAIR_WEIGHTS ((const uint32_t *)0x146d658)     // 128 words of Fuji's program
#define STILLS(at) REG(0xfff40000u + (at))
#define SCALER(at) REG(0xfff65000u + (at))
#define ENCODER(at) REG(0xfff62000u + (at))
#define DECODER(at) REG(0xfff63000u + (at))
#define CLOCKS(at) REG(0xfff88000u + (at))
#define PAST_CACHE(at) ((at) | 0x40000000u)
// These pull lines 49 and 61, and 74, 76 and 77 of Fuji's core. Writing ones forgets that they did.
#define PROCESSOR_WAITS REG(0xfffb30e4)
#define ENCODER_WAITS REG(0xfffb30e8)

// Runs of registers from 0xfff40000 on: `n` words, or one word for all `n`.
#define NEXT(at, n) ((at) << 16 | (n))
#define SAME(at, n) ((at) << 16 | 0x8000 | (n))
static const uint32_t processor_setup[] = {
    NEXT(0x4000, 1), 0x1000001,
    NEXT(0x4018, 1), 0x3fff0000,
    NEXT(0x402c, 1), 0x100,
    NEXT(0x4200, 4), 0x201, 0x201, 0x1010201, 0x300030,
    NEXT(0x4214, 7), 0x1010204, 0x1e0307, 0xf0f, 0x9030102, 0xa, 0xc800c8, 0x81010,
    // one curve, and its segments
    NEXT(0x4300, 1), 0x101,
    NEXT(0x431c, 2), 0x65554322, 6,
    NEXT(0x435c, 1), 0x3fff0000,
    SAME(0x4360, 28), 0,
    NEXT(0x1000, 3), 0, 0, 0x1010000,
    SAME(0x100c, 29), 0,
    NEXT(0x4630, 1), 0,
    NEXT(0x463c, 1), 0,
    // color: without a film's own change of single hues, and without toning
    NEXT(0x4500, 1), 0x31110111,
    NEXT(0x452c, 1), 0xc8a06428,
    NEXT(0x4538, 3), 0x80, 0x80, 0x80,
    SAME(0x4544, 7), 0,
    NEXT(0x4560, 1), 0xe6c87840,
    SAME(0x4564, 5), 0xfe0000,
    NEXT(0x4578, 1), 0x320404,
    NEXT(0x4600, 2), 0x101, 0,
    NEXT(0x460c, 3), 0x4010, 0x100010, 0x10,
    SAME(0x4618, 5), 0,
    NEXT(0x4700, 7), 2, 0x230100, 0x3ed03cd, 0x903ec, 2, 0, 0x966432,
    NEXT(0x4720, 3), 0xa47f, 0x7f000080, 0x7f00,
    NEXT(0x4730, 10), 0, 0xf, 0, 0x10001000, 0x10001000, 0xff, 0x404051f, 0x203, 0, 0x380040,
    // light by level: how much each color counts, then look_lifts, and what follows
    NEXT(0x4100, 2), 1, 0xc0e06,
    NEXT(0x4134, 16), 0x65554322, 6, 0x540000, 0x10000ac, 0x1ac0154, 0x2a90200, 0x4000357, 0x6ac0554,
        0xaa90800, 0x10000d57, 0x155712a9, 0x1aa91800, 0x20001d57, 0x2aac2554, 0x35543000, 0x3fff3aaf,
};
// Tables of 41 words. The first word opens them. Those not here are flat, and 0x4800 = 0 closes all.
static const uint32_t processor_tables[] = {
    NEXT(0x4800, 1), 0x157f9fc,
    SAME(0x4804, 7), 0,
    SAME(0x4c00, 8), 0x4000400,
    NEXT(0x4c20, 33), 0x3ff, 0x40100, 0x401b4, 0x8a03ff, 0x8a03ff, 0x40168, 0x40204, 0x40184, 0, 0, 0,
        0x40007fe, 0x4000400, 0x40007fe, 0x4000400, 0x40007fe, 0x40007fe, 0x40003ff, 0x4000400, 0x40003ff,
        0x40003ff, 0x40003ff, 0x4000000, 0x3ff0400, 0x3ff0400, 0x40003ff, 0x4000400, 0x4000400, 0x4000400,
        0x40003ff, 0x4000400, 0x40003ff, 0x3ff,
    NEXT(0x4d00, 27), 0x3ff0400, 0x400, 0x4000400, 0x40003ff, 0x3ff03ff, 0x4000400, 0x4000400, 0x4000400,
        0x3ff0400, 0x4000400, 0x3ff0400, 0x3ff0400, 0x3ff0400, 0x400, 0x4000400, 0x40003ff, 0x3ff03ff,
        0x4000400, 0x20400, 0, 0, 0x40000, 0x30000, 0x7ff0000, 0x7ff, 0, 0x7ff0000,
    SAME(0x4d6c, 13), 0x7ff07ff,
    NEXT(0x4da0, 1), 0x7ff,
    SAME(0x4e00, 40), 0x7ff07ff,
    NEXT(0x4ea0, 1), 0x7ff,
    SAME(0x4f00, 12), 0x7ff07ff,
    NEXT(0x4f30, 4), 0x70007ff, 0x107ff, 0x20000, 0x7ff0000,
    SAME(0x4f40, 24), 0x7ff07ff,
    NEXT(0x4fa0, 1), 0x7ff,
};
enum { TABLES_FLAT = 0x5000, TABLES_END = 0x6000 };

// Noise reduction and sharpening, at ISO 200, 400, 800, 1600, 3200 and 6400. The first ones follow the
// noise of the sensor, whose ISO is a wider range's stops lower. The others follow the photo's ISO.
enum { PROCESSOR_SENSOR = 7 };
static const struct { uint32_t at, value[PROCESSOR_STEPS]; } processor_noise[] = {
    { 0x4004, { 0x4005002, 0x4005002, 0x4005002, 0x4005002, 0x4006b02, 0x4006b02 } },
    { 0x4008, { 0x58b0097, 0xb210097, 0x16390097, 0x2c220097, 0x3f2c0097, 0x3f2c0097 } },
    { 0x400c, { 0x2c5, 0x58f, 0xb19, 0x160b, 0x1f8e, 0x1f8e } },
    { 0x401c, { 0x29001d, 0x2f003b, 0x350076, 0x3900ec, 0x3900ec, 0x3900ec } },
    { 0x4020, { 0x1d0029, 0x230047, 0x2a0081, 0x3100f4, 0x3100f4, 0x3100f4 } },
    { 0x4024, { 0x190032, 0x1d0053, 0x23008f, 0x2a0101, 0x2a0101, 0x2a0101 } },
    { 0x4028, { 0x16003f, 0x17006a, 0x1a00b1, 0x1f012d, 0x1f012d, 0x1f012d } },
    { 0x4010, { 0x960096, 0x960096, 0x960096, 0x960096, 0x8c008c, 0x8c008c } },
    { 0x4014, { 0x180096, 0x180096, 0x180096, 0x180096, 0x18008c, 0x18008c } },
    { 0x4210, { 0x4000a, 0x4000a, 0x4000a, 0x400ff, 0x400ff, 0x400ff } },
    { 0x4504, { 0x630324, 0x630324, 0x940298, 0x940298, 0x940298, 0x940298 } },
    { 0x4508, { 0x7b9000d, 0x7b9000d, 0x7990021, 0x7990021, 0x7990021, 0x7990021 } },
    { 0x450c, { 0x607f7, 0x607f7, 0x1007e9, 0x1007e9, 0x1007e9, 0x1007e9 } },
    { 0x4510, { 0x50029, 0x50029, 0xc0037, 0xc0037, 0xc0037, 0xc0037 } },
    { 0x4514, { 0x207fd, 0x207fd, 0x507f7, 0x507f7, 0x507f7, 0x507f7 } },
    { 0x4518, { 0x7fe07ef, 0x7fe07ef, 0x7fc07ed, 0x7fc07ed, 0x7fc07ed, 0x7fc07ed } },
    { 0x451c, { 0x7ff0001, 0x7ff0001, 0x7fe0003, 0x7fe0003, 0x7fe0003, 0x7fe0003 } },
    { 0x4520, { 0, 0, 1, 1, 1, 1 } },
    { 0x4530, { 0x80, 0x80, 0x80, 0x80, 0x80, 0x10080 } },
    { 0x4534, { 0x80, 0x80, 0x80, 0x80, 0x80, 0x10080 } },
    { 0x4608, { 0, 0, 0, 0, 0x202, 0x2020202 } },
    { 0x462c, { 0x1000001, 0x1000001, 0x1000001, 1, 1, 1 } },
    { 0x4634, { 0x20181818, 0x20181818, 0x20181818, 0x20202020, 0x20202020, 0x20202020 } },
    { 0x4638, { 0, 0, 0, 1, 1, 1 } },
    { 0x4640, { 0, 0, 0, 0x20202020, 0x20202020, 0x20202020 } },
    { 0x472c, { 0x28, 0x28, 0x28, 0x1e, 0xa, 0xa } },
};
// The same at a dynamic range of 100 %, and at more.
static const uint32_t processor_range[2][PROCESSOR_STEPS] = {
    { 0, 0, 0, 0x1010101, 0x1010101, 0x1010101 }, { 0, 0x2020202, 0x2020404, 0x4040606, 0x3030404, 0 },
};
// The RAW filter in front, from ISO 1600 on. Before that it is off.
static const uint32_t processor_filter[9] = { 0, 0, 0, 0, 0x2040404, 0xff040404, 0x2070014, 0x508000f, 0x7061464 };

// Fuji turns the clocks of these blocks on for as long as it needs them.
static bool processor_taken(void) { return (CLOCKS(0x2c) & 0xf70040) || (CLOCKS(0x30) & 0x180); }

static void processor_write(const uint32_t *from, uint32_t bytes)
{
    for (const uint32_t *end = from + bytes / 4; from < end;) {
        uint32_t at = *from >> 16, n = *from & 0x7fff, step = *from & 0x8000 ? 0 : 1;
        for (from++; n--; at += 4, from += step) STILLS(at) = *from;
        from += !step;
    }
}

static bool processor_wait(volatile uint32_t *at, uint32_t mask, uint32_t value, uint32_t per_ms)
{
    struct clock c = start_clock(per_ms);
    while ((*at & mask) != value)
        if (tick(&c) > PROCESSOR_PATIENCE) return false;
    return true;
}

// Fuji's settings are for ISO 200, 400 and so on. This is the nearest.
static unsigned processor_step(uint32_t iso)
{
    unsigned step = 0;
    while (step < PROCESSOR_STEPS - 1 && iso > 283u << step) step++;
    return step;
}

static bool repair_stop(uint32_t per_ms)
{
    REPAIR(0) = 0;
    bool done = processor_wait(&REPAIR(0), 0x10000, 0x10000, per_ms);
    REPAIR(0x1c) = 0x1f;
    return done;
}

// New values for the samples of one list, in the mosaic at `raw`.
static bool processor_repair(uint32_t raw, const struct repair *r, uint32_t per_ms)
{
    CLOCKS(0x2c) |= 1 << 6;
    REPAIR(0x20) = 0;
    bool done = repair_stop(per_ms);
    if (done) {
        REPAIR(0) = 0x10100;
        REPAIR(0x04) = raw + 2 * (REPAIR_LEFT + r->left);
        REPAIR(0x08) = KZ_RAW_W;
        for (unsigned i = 0; i < 128; i++) REPAIR(0x30 + 4 * i) = REPAIR_WEIGHTS[i];
        REPAIR(0x0c) = (uint32_t)r->list & ~PAST_CACHE(0);
        REPAIR(0x10) = r->count;
        REPAIR(0x14) = 0;
        REPAIR(0x20) = 0x1f;
        barrier();
        REPAIR(0) |= r->mode;
        done = processor_wait(&REPAIR(0x18), 1, 1, per_ms);
        REPAIR(0x1c) = 0x1f;
    }
    REPAIR(0x20) = 0;
    PROCESSOR_WAITS = 1 << 17;
    done = repair_stop(per_ms) && done;
    CLOCKS(0x2c) &= ~(1u << 6);
    barrier();
    return done;
}

static void processor_reset(void)
{
    STILLS(0) = 1;
    for (unsigned i = 0; i < 1000 && !(STILLS(0) >> 16 & 1); i++) {}
    STILLS(0) = 0x10000;
    (void)STILLS(0);
}

// The mosaic at `raw` becomes PROCESSOR_PICTURE, two pixels in each word: bytes Y Y Cb Cr.
static bool processor_develop(uint32_t raw, const struct kz_dng *photo, uint32_t per_ms)
{
    static const uint32_t on[5] = { 1 << 18, 1 << 20, 1 << 21, 1 << 22, 1 << 23 };
    static const uint8_t clear[5][2] = { { 0x08, 0x10 }, { 0x18, 0x74 }, { 0x84, 0x90 }, { 0xa0, 0xa8 }, { 0xb0, 0xbc } };
    uint32_t was = CLOCKS(0x10);
    CLOCKS(0x10) = 0;
    CLOCKS(0x2c) |= 1 << 17;
    CLOCKS(0x2c) |= 1 << 16;
    REG(0xfff30000) = 0;
    REG(0xfff38000) = 0;
    for (unsigned i = 0; i < 5; i++)
        for (uint32_t at = clear[i][0]; at <= clear[i][1]; at += 4) STILLS(at) = 0;
    processor_reset();
    STILLS(0x84) = 0x703f000f;                          // nothing is waiting
    for (unsigned i = 0; i < 5; i++) CLOCKS(0x2c) |= on[i];

    unsigned step = processor_step(photo->iso), sensor = processor_step(photo->iso >> photo->stops);
    processor_write(processor_setup, sizeof processor_setup);
    for (unsigned i = 0; i < sizeof processor_noise / sizeof *processor_noise; i++)
        STILLS(processor_noise[i].at) = processor_noise[i].value[i < PROCESSOR_SENSOR ? sensor : step];
    STILLS(0x471c) = processor_range[photo->stops != 0][step];
    const struct look *look = &looks[photo->look];
    for (unsigned i = 0; i < 3; i++) {
        const int16_t *m = look->light + 3 * i;
        STILLS(0x4304 + 8 * i) = (m[0] & 0x1fff) | (uint32_t)(m[1] & 0x1fff) << 16;
        STILLS(0x4308 + 8 * i) = m[2] & 0x1fff;
    }
    for (unsigned i = 0; i < LOOK_LIFT; i++) STILLS(0x4108 + 4 * i) = look_lifts[photo->stops][i];
    for (unsigned i = 0; i < LOOK_CURVE; i++) STILLS(0x4324 + 4 * i) = look->words[LOOK_MATRIX + i];
    for (unsigned i = 0; i < LOOK_CHROMA; i++) STILLS(0x4524 + 4 * i) = look->words[LOOK_MATRIX + LOOK_CURVE + i];
    processor_write(processor_tables, sizeof processor_tables);
    for (uint32_t at = TABLES_FLAT; at < TABLES_END; at += 0x100)
        for (unsigned i = 0; i < PROCESSOR_TILE; i++) STILLS(at + 4 * i) = i < PROCESSOR_TILE - 1 ? 0x7ff07ff : 0x7ff;
    STILLS(0x4800) = 0;
    for (unsigned i = 0; i < 5; i++) STILLS(0x4400 + 4 * i) = 0;

    uint16_t gains[3];
    kz_dng_gains(photo, gains);
    REG(0xfff30000) = step < 3 ? 0 : 0x4000;
    for (unsigned i = 0; i < 9; i++) REG(0xfff300b4 + 4 * i) = step < 3 ? 0 : processor_filter[i];
    REG(0xfff38000) = 1;
    for (unsigned i = 1; i < 5; i++) REG(0xfff38000 + 4 * i) = 0;       // black is 0 in the mosaic
    REG(0xfff38000) = 0x101;
    REG(0xfff38054) = (uint32_t)gains[0] << 16 | gains[1];
    REG(0xfff38058) = (uint32_t)gains[2] << 16 | 256;
    REG(0xfff3805c) = 0x2000e;

    STILLS(0x08) = 0x1000d;
    STILLS(0x0c) = 0xc0000;
    STILLS(0x10) = 0x2000140;
    STILLS(0x24) = 0x3fb83fc4;
    STILLS(0x64) = (PROCESSOR_IN_W - 1) << 16 | (PROCESSOR_IN_H - 1);
    STILLS(0x50) = PAST_CACHE(raw);
    STILLS(0x44) = KZ_RAW_W;
    STILLS(0x58) = PAST_CACHE(PROCESSOR_PICTURE);
    STILLS(0x48) = PROCESSOR_PITCH;
    STILLS(0x18) = 0x604c0140;
    STILLS(0x2c) = 0;
    STILLS(0x38) = KZ_PHOTO_W << 16 | KZ_PHOTO_H;
    STILLS(0x88) = 0xc003c004;
    STILLS(0x8c) = 0xc0000000;
    STILLS(0xa0) = 0xfb5a0000;
    STILLS(0xa4) = 0xfb000000;
    STILLS(0xa8) = 0xfb000000;
    barrier();
    STILLS(4) = 1;
    bool done = processor_wait(&STILLS(0x84), 1, 1, per_ms);

    STILLS(0x84) = 1;
    processor_reset();
    processor_reset();
    REG(0xfff30000) = 0;
    REG(0xfff38000) = 0;
    CLOCKS(0x2c) &= ~(1u << 17);
    CLOCKS(0x10) = was;
    CLOCKS(0x2c) &= ~(1u << 18);
    CLOCKS(0x2c) &= ~(1u << 16);
    for (unsigned i = 1; i < 5; i++) CLOCKS(0x2c) &= ~on[i];
    PROCESSOR_WAITS = 1 << 29;
    barrier();
    return done;
}

// The scaler, the encoder and the decoder share clocks. These two are off while they work.
static void codec_clocks(uint32_t bit, uint32_t was[2])
{
    was[0] = CLOCKS(0x14);
    was[1] = CLOCKS(0x18);
    CLOCKS(0x14) = 0;
    CLOCKS(0x18) = 0;
    CLOCKS(0x30) |= bit;
}
static void codec_clocks_back(const uint32_t was[2])
{
    CLOCKS(0x30) &= ~(1u << 8);
    CLOCKS(0x30) &= ~(1u << 7);
    CLOCKS(0x14) = was[0];
    CLOCKS(0x18) = was[1];
}

// The encoder and the decoder start and end alike. `events` is where each tells what happened.
static bool codec_reset(uint32_t base, uint32_t events, uint32_t per_ms)
{
    REG(base + 0x118) = 1;
    if (!processor_wait(&REG(base + events), 0x10000, 0x10000, per_ms)) return false;
    REG(base + events) = 0x10000;
    REG(base) = 0x100;
    return processor_wait(&REG(base), 0x100, 0, per_ms);
}
#define encoder_reset(per_ms) codec_reset(0xfff62000, 0x24, per_ms)
#define decoder_reset(per_ms) codec_reset(0xfff63000, 0x04, per_ms)

static bool scaler_stop(uint32_t per_ms)
{
    SCALER(0) = 0;
    return processor_wait(&SCALER(0), 0x10000, 0x10000, per_ms);
}

// How to get from w x h to tw x th: how often the scaler first halves both sides, and its
// steps across and down in 1/4096 of a pixel. False if it cannot shrink that much.
static bool scaler_plan(unsigned w, unsigned h, unsigned tw, unsigned th, uint32_t plan[3])
{
    unsigned skip = 0;
    while (skip < 2 && w >> (skip + 1) >= tw && h >> (skip + 1) >= th) skip++;
    plan[0] = skip;
    plan[1] = divide(((w >> skip) - 1) << 12, tw - 1);
    plan[2] = divide(((h >> skip) - 1) << 12, th - 1);
    return plan[1] <= 5 << 11 && plan[2] < 0x4200;
}

// Pixels at `from`, w x h, become tw x th at `to`, or go to the encoder if that is 0. The
// widths and pitches, from line to line, are multiples of 16, and th is one of 8.
static bool scaler_setup(uint32_t from, unsigned pitch, unsigned w, unsigned h,
                         uint32_t to, unsigned to_pitch, unsigned tw, unsigned th)
{
    uint32_t plan[3];
    if (!scaler_plan(w, h, tw, th, plan)) return false;
    uint32_t skip = plan[0], last = ((h >> skip) - 1) << skip << 16 | ((w >> skip) - 1) << skip;
    SCALER(0x04) = to ? 0 : 0x40;
    SCALER(0x34) = skip;
    SCALER(0x38) = plan[1] == 0x1000 ? 0xfff : plan[1];
    SCALER(0x3c) = plan[2] == 0x1000 ? 0xfff : plan[2];
    SCALER(0x10) = from;
    SCALER(0x14) = pitch;
    SCALER(0x18) = h << 16 | w;
    SCALER(0x1c) = to;
    SCALER(0x20) = to_pitch;
    SCALER(0x24) = 0;
    SCALER(0x28) = th << 16 | tw;
    SCALER(0x2c) = skip == 2;
    SCALER(0x30) = 0;
    SCALER(0x50) = last;
    SCALER(0x54) = (th - 1) << 16 | (tw - 1);
    SCALER(0x40) = 0x1000;
    SCALER(0x44) = 0x1000;
    SCALER(0x48) = 0;
    SCALER(0x4c) = 0x10001;
    SCALER(0x58) = last;
    for (uint32_t at = 0x60; at <= 0xd8; at += 4) SCALER(at) = 0x10000;
    return true;
}

// The picture as a JPEG at `to`, a multiple of 16: all of the file from the tables to the end,
// after two bytes that the hardware keeps for itself. The quantizers are in the order of the
// file. Returns the bytes with those two, 0 if they are more than `room`, or below 0.
static int32_t processor_encode(uint32_t to, uint32_t room, const uint8_t quantizers[2][64], uint32_t per_ms)
{
    uint32_t was[2], status = 0;
    int32_t bytes = -1;
    codec_clocks(1 << 8, was);
    bool fine = scaler_stop(per_ms);
    SCALER(0x144) = 0x3f;
    CLOCKS(0x30) |= 1 << 7;
    fine = fine && encoder_reset(per_ms) &&
           scaler_setup(PROCESSOR_PICTURE, PROCESSOR_PITCH, KZ_PHOTO_W, KZ_PHOTO_H,
                        0, KZ_PHOTO_W, KZ_PHOTO_W, KZ_PHOTO_H);
    if (fine) {
        ENCODER(0) = 4;
        ENCODER(0x28) = 0xfd0000;
        ENCODER(0x40) = 1;
        ENCODER(0x44) = KZ_PHOTO_H << 16 | KZ_PHOTO_W;
        ENCODER(0x48) = 0;
        ENCODER(0x4c) = 0;
        ENCODER(0x50) = 0;
        ENCODER(0x80) = PROCESSOR_RESTART;
        ENCODER(0x100) = PAST_CACHE(PROCESSOR_PICTURE);
        ENCODER(0x10c) = PAST_CACHE(to);
        ENCODER(0x110) = room;
        ENCODER(0x11c) = 0;
        ENCODER(0x120) = 2;                             // from the scaler
        ENCODER(0x124) = 0;
        ENCODER(0x128) = 0;
        ENCODER(0x84) = 0x100;
        for (const uint8_t *q = quantizers[0]; q < quantizers[0] + 128; q += 4)
            ENCODER(0x8c) = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
        ENCODER(0x84) = 1;

        SCALER(0x140) = 0;
        SCALER(0x148) = 0x21;
        barrier();
        SCALER(0) = 0x10001;
        ENCODER(0) = 5;
        struct clock c = start_clock(per_ms);
        while (!((status = ENCODER(0x24)) & 0x30) && tick(&c) <= PROCESSOR_PATIENCE) {}
        ENCODER(0x24) = 0x10;
        if (status & 0x10) bytes = (int32_t)ENCODER(0x94);
        else if (status & 0x20) bytes = 0;
    }
    scaler_stop(per_ms);
    encoder_reset(per_ms);
    codec_clocks_back(was);
    ENCODER_WAITS = 1 << 13;
    barrier();
    return bytes;
}

// The JPEG at `from`, a multiple of 128, becomes pixels at `to`, like PROCESSOR_PICTURE's. The
// hardware reads the size from the file. Its lines are filled up to a multiple of 16 pixels.
static bool processor_decode(uint32_t from, uint32_t bytes, uint32_t to, uint32_t room, uint32_t per_ms)
{
    uint32_t was[2], status = 0;
    codec_clocks(1 << 7, was);
    if (decoder_reset(per_ms)) {
        DECODER(0x08) = 0xfd0020;
        DECODER(0xa0) = 0;                              // at full size
        DECODER(0x100) = PAST_CACHE(to);
        DECODER(0x104) = room;
        DECODER(0x10c) = PAST_CACHE(from);
        DECODER(0x110) = bytes;
        for (uint32_t at = 0x11c; at <= 0x128; at += 4) DECODER(at) = 0;
        barrier();
        DECODER(0) |= 1;
        processor_wait(&DECODER(4), 0x10, 0x10, per_ms);
        status = DECODER(4);
        DECODER(4) = status;
        DECODER(0x14) = DECODER(0x14);
    }
    bool done = decoder_reset(per_ms) && (status & 0x10);
    codec_clocks_back(was);
    ENCODER_WAITS = 1 << 12;
    barrier();
    return done;
}

// Two pixels of such a picture, as red, green and blue bytes.
static inline uint8_t processor_level(int v)
{
    uint32_t to;
    __asm__("usat %0, #8, %1" : "=r"(to) : "r"(v));
    return (uint8_t)to;
}
static inline void processor_colors(uint32_t two, uint8_t rgb[6])
{
    int blue = (int)(two >> 16 & 255) - 128, red = (int)(two >> 24) - 128;
    int r = (5743 * red + 2048) >> 12, g = (1410 * blue + 2925 * red + 2048) >> 12, b = (7258 * blue + 2048) >> 12;
    for (unsigned i = 0; i < 6; i += 3, two >>= 8) {
        int l = two & 255;
        rgb[i] = processor_level(l + r);
        rgb[i + 1] = processor_level(l - g);
        rgb[i + 2] = processor_level(l + b);
    }
}

// The scaler makes whole blocks of eight lines. For a height in between Fuji has it go on at the
// same scale with what is below the picture in RAM, and does not show the lines from there.
static unsigned scaler_blocks(unsigned th) { return (th + 7) & ~7u; }
static unsigned scaler_lines(unsigned h, unsigned th) { return divide(h * scaler_blocks(th), th); }

// Pixels at `from`, w x h in lines of `pitch`, become tw x th at `to`, in lines of to_pitch.
static bool processor_shrink(uint32_t from, unsigned pitch, unsigned w, unsigned h,
                             uint32_t to, unsigned to_pitch, unsigned tw, unsigned th, uint32_t per_ms)
{
    uint32_t was[2];
    codec_clocks(1 << 8, was);
    bool done = scaler_stop(per_ms);
    SCALER(0x144) = 0x3f;
    if (done && (done = scaler_setup(from, pitch, w, scaler_lines(h, th), to, to_pitch, tw, scaler_blocks(th)))) {
        SCALER(0x140) = 0;
        SCALER(0x148) = 0x21;
        barrier();
        SCALER(0) = 0x10001;
        done = processor_wait(&SCALER(0x144), 0x20, 0x20, per_ms);
        SCALER(0x144) = 0x20;
    }
    done = scaler_stop(per_ms) && done;
    SCALER(0x148) = 0;
    codec_clocks_back(was);
    ENCODER_WAITS = 1 << 10;
    barrier();
    return done;
}
#undef NEXT
#undef SAME
#endif
