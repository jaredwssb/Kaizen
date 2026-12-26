#include "xe2/lens.h"
#include "focus.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Words that Fuji's software and a lens really exchange.
static void words(void)
{
    assert(lens_word(LENS_CAMERA, 0xb801, false) == 0xb8010626u && lens_word(LENS_CALM, 0, false) == 0x00003fc6u);
    assert(lens_confirm(0xb8010626u, 0, 0) == lens_word(0, 0x810, true) && lens_confirm(0, 0, 0xb8010626u) == 0x0800862au);
    assert(lens_confirm(0, 0, 0x00003fc6u) == 0x0800bfd8u && lens_confirm(0, 0, 0) == 0x08108022u);
    for (unsigned i = 0; i < 100000; i++) {
        unsigned about = (unsigned)rand() & 0x1ff, content = (unsigned)rand() & 0xffff;
        uint32_t word = lens_word(about, content, i & 1);
        assert(lens_valid(word) && lens_about(word) == about && word >> 16 == content);
        assert(!lens_valid(word ^ 1u << rand() % 32));
    }
    assert(lens_valid(0) && !lens_ring_speed(0x4c0) && lens_ring_speed(0x4c8) == 1 && lens_ring_speed(0x7c8) == 4 && lens_ring_speed(0x2c8) == -3);
}

static void put(uint8_t *at, unsigned value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
}

// A zoom with eight places, F2.8 to F4 at its ends, and up to F22.
static void data(void)
{
    enum { BLOCKS = 43 };
    static uint8_t file[BLOCKS * LENS_BLOCK], *own = file + (BLOCKS - 4) * LENS_BLOCK;
    static const uint16_t f[] = {280, 320, 360, 400, 450, 500, 560, 640, 710, 800, 900, 1000, 1100, 1300, 1400, 1600, 1800, 2000, 2200};
    struct lens lens;
    assert(!lens_read(file, BLOCKS, 0, &lens));
    own[0x47] = 0x55;
    own[0x48] = 0xaa;
    own[0xf80] = 8;
    own[0xf82] = sizeof f / sizeof *f;
    strcpy((char *)own + 0x4a, "XF18-55mmF2.8-4 R LM OIS");
    for (unsigned i = 0; i < sizeof f / sizeof *f; i++) put(file + 0x530 + 2 * i, f[i]);
    for (unsigned zoom = 0; zoom < 8; zoom++) {
        file[0x2c8 + zoom] = (uint8_t)(zoom * 3 / 7);
        file[0x32d + zoom] = 18;
        put(file + 0x134 + 2 * zoom, 180 + zoom * 370 / 7);
        put(own + 0x317 + 2 * zoom, zoom ? 200 : 0xff9c);
        put(own + 0x572 + 2 * zoom, 4000);
        put(own + 0x1674 + 2 * zoom, 5000);
        for (unsigned i = 0; i < 19; i++) file[0x12600 + LENS_CODES * zoom + i] = (uint8_t)i;
    }
    assert(lens_read(file, BLOCKS, 0, &lens) && lens.infinity == -100 && lens.near == 3900 && lens.scan == 5000);
    assert(!strcmp(lens.name, "XF18-55mmF2.8-4 R LM OIS") && lens.zooms == 8 && lens.focal == 180 && lens.shortest == 180 && lens.longest == 550);
    assert(lens.bright[0] == 280 && lens.bright[1] == 400 && !lens.first && lens.f[0] == 280 && lens.f[18] == 2200);
    assert(lens_read(file, BLOCKS, 7, &lens) && lens.focal == 550 && lens.first == 3 && lens.f[3] == 400 && lens.infinity == 200);
    assert(lens_read(file, BLOCKS, 90, &lens) && lens.focal == 550);
    // What cannot be right.
    static const struct { unsigned at; uint8_t value; } wrong[] = {{0x48, 0}, {0xf80, 0}, {0xf82, 40}, {0x573, 0x90}};
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        uint8_t kept = own[wrong[i].at];
        own[wrong[i].at] = wrong[i].value;
        assert(!lens_read(file, BLOCKS, 0, &lens));
        own[wrong[i].at] = kept;
    }
    file[0x12600 + 5] = 40;
    assert(!lens_read(file, BLOCKS, 0, &lens) && lens_read(file, BLOCKS, 1, &lens) && !lens_read(file, 20, 1, &lens));
    uint8_t record[128] = {[0x62] = 1, [0x63] = 0x09};
    assert(!lens_counts(record));
    record[0x63] = 0x10;
    assert(lens_counts(record));
}

// A lens and a sensor. The lens needs some time for each start, and a picture says where the lens was
// while it was exposed.
struct bench { int first, last, scan, fastest, wide, noise; bool flat; uint32_t bright; };
static uint32_t sharpness(const struct bench *b, double at, double best)
{
    double off = (at - best) / b->wide, most = b->bright;
    double sharp = b->flat ? most / 20 : most / 20 + most / (1 + off * off);
    return (uint32_t)(sharp * (1 + b->noise / 1000.0 * (rand() % 2001 - 1000) / 1000.0));
}
// Milliseconds. Leaves the lens at *at.
static int search(struct focus *f, const struct bench *b, double *at, double best)
{
    enum { START_MS = 15 };
    double to = *at, speed = 0, was = *at;
    bool moves = false;
    int wait = 0, ms = 0, order = 0;
    focus_begin(f, (int)*at, b->first, b->last, b->scan);
    for (; f->state != FOCUS_OVER; ms++) {
        assert(ms < 5000);
        if (ms % 55 == 0 || ms % 55 == 18 || ms % 55 == 37) {
            focus_picture(f, (int)was, sharpness(b, was, best));
            was = *at;
        }
        // An order takes some time to get to the lens, which can arrive meanwhile where it was to go before.
        if (!f->go.now) order = rand() % 9;
        else if (!order--) {
            f->go.now = false;
            to = f->go.to;
            assert(to >= b->first && to <= b->last);
            speed = f->go.speed ? f->go.speed : b->fastest;
            moves = true;
            wait = START_MS;
            continue;
        }
        if (moves && wait) wait--;
        else if (moves) {
            double step = speed / 1000;
            if (*at < to) *at = *at + step > to ? to : *at + step;
            else *at = *at - step < to ? to : *at - step;
            if (*at == to) {
                moves = false;
                focus_rests(f);
            }
        }
    }
    return ms;
}

static void searches(void)
{
    static const struct bench benches[] = {
        {100, 1800, 3000, 20000, 60, 0, false, 250000}, {100, 1800, 3000, 20000, 60, 20, false, 250000},
        {100, 1800, 3000, 20000, 30, 20, false, 250000}, {100, 1800, 3000, 20000, 400, 20, false, 250000},
        {100, 1800, 3000, 6000, 60, 40, false, 250000}, {-100, 3900, 5000, 30000, 300, 20, false, 4000}, {0, 700, 900, 5000, 30, 10, false, 1 << 28}, {0, 90, 150, 1000, 10, 10, false, 90000},
    };
    struct focus f;
    // The motor can stop before the frame at the limit has arrived.
    focus_begin(&f, 1500, 100, 1800, 3000);
    f.go.now = false;
    focus_picture(&f, 300, 100);
    focus_picture(&f, 220, 200);
    focus_rests(&f);
    focus_picture(&f, 160, 400);
    focus_picture(&f, 100, 800);
    assert(f.state == FOCUS_NEARS && (f.end == 100 || f.past <= 100));
    focus_begin(&f, 1500, 100, 1800, 3000);
    f.go.now = false;
    for (int i = 0; i < FOCUS_MOST; i++) focus_picture(&f, 1500 - i, 100 + i);
    focus_rests(&f);
    focus_picture(&f, 100, 300);
    assert(f.go.now);
    for (unsigned i = 0; i < sizeof benches / sizeof *benches; i++) {
        const struct bench *b = benches + i;
        int most = 0, longest = 0, sum = 0, missed = 0, whole = b->last - b->first;
        for (unsigned n = 0; n < 2000; n++) {
            double best = b->first + rand() % (whole + 1), at = b->first + rand() % (whole + 1);
            int ms = search(&f, b, &at, best), off = abs((int)(at - best));
            if (!f.found) missed++;
            else if (off > most) most = off;
            if (ms > longest) longest = ms;
            sum += ms;
        }
        printf("      Focus, range %d at %d a second: at most %d beside the best place, %d of 2000 not found, %d ms, up to %d ms\n",
               whole, b->scan, most, missed, sum / 2000, longest);
        assert(!missed && most <= b->wide / 2 && longest < 2000);
    }
    // Nothing to see: the lens goes back to where it was.
    struct bench flat = benches[1];
    flat.flat = true;
    double at = 700;
    for (unsigned n = 0; n < 2000; n++) {
        at = 100 + rand() % 1701;
        double before = at;
        assert(search(&f, &flat, &at, 0) < 2500 && !f.found && at == before);
    }
    // Followed: three pictures in a row have to be worse.
    at = 700;
    search(&f, benches, &at, 900);
    assert(f.found && !focus_lost(&f, 0) && !focus_lost(&f, 0) && !focus_lost(&f, f.kept) && !focus_lost(&f, 0) && !focus_lost(&f, 0) && focus_lost(&f, 0));
}

int test_lens(void)
{
    words();
    data();
    searches();
    puts("PASS  Lens: messages, data of a zoom, and the search for the focus (host)");
    return 0;
}
