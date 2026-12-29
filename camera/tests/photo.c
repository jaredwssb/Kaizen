#include "media/baseline.h"
#include "media/dng.h"
#include "media/jpeg.h"
#include "media/photo.h"
#include "xe2/develop.h"
#include "xe2/film.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 480, H = 96, EDGE = 6, PITCH = W + 2 * EDGE };
static uint16_t mosaic[H + 12][PITCH];
static int16_t luma[8][W], blue[8][W / 2], red[8][W / 2];
static uint8_t file[1 << 20], shown[H][W][3], preview[KZ_PREVIEW_W * KZ_PREVIEW_H * 3];
static struct kz_encoder encoder;
static struct kz_develop light;

static unsigned at(const uint8_t *p, unsigned bytes)
{
    unsigned value = 0;
    while (bytes--) value = value << 8 | p[bytes];
    return value;
}

// A JPEG in memory, read as Review reads one.
static struct kz_jpeg jpeg;
static struct kz_card card;
static struct kz_stream stream;
static bool opened(const uint8_t *from, unsigned bytes)
{
    memset(&card, 0, sizeof card);
    kz_add(&card, 0, from, bytes, KZ_JPG);
    assert(card.count == 1 && card.files[0].memory == from);
    return kz_open(&stream, &card, 0) && kz_jpeg_open(&jpeg, &stream);
}

static uint8_t byte(double v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + 0.5); }
static void draw(void *user, const struct kz_band *band)
{
    (void)user;
    for (unsigned y = 0; y < band->h; y++)
        for (unsigned x = 0; x < band->w; x++) {
            if (band->y + y >= H || band->x + x >= W) continue;
            unsigned c = (y >> band->down) * band->chroma_pitch + (x >> band->across);
            double l = band->part[0][y * band->pitch + x], b = band->part[1][c] - 128.0, r = band->part[2][c] - 128.0;
            uint8_t *to = shown[band->y + y][band->x + x];
            to[0] = byte(l + 1.402 * r);
            to[1] = byte(l - 0.344136 * b - 0.714136 * r);
            to[2] = byte(l + 1.772 * b);
        }
}

static uint8_t *develop(uint8_t *to, uint8_t *end, unsigned coarse)
{
    if (!kz_encode_start(&encoder, to, end, W, H, coarse, 6)) return NULL;
    for (unsigned y = 0; y < H; y += 8) {
        for (unsigned i = 0; i < 8; i++)
            develop_row(&light, &mosaic[EDGE + y + i][EDGE], PITCH, y + i, W, luma[i], blue[i], red[i]);
        if (!kz_encode_row(&encoder, luma[0], blue[0], red[0], W, W / 2)) return NULL;
    }
    return kz_encode_end(&encoder);
}

// Photos of any shape in tiles of 3:2. The numbers for the camera's shapes are Fuji's.
static void fitting(void)
{
    static const struct { uint16_t w, h, x, y, tw, th; } known[] = {
        {4896, 3264, 0, 0, 720, 480}, {1920, 1280, 0, 0, 720, 480}, {4896, 2760, 0, 37, 720, 405},
        {3264, 3264, 120, 0, 480, 480}, {9600, 1440, 0, 186, 720, 108}, {2160, 9600, 306, 0, 108, 480},
        {1600, 1200, 40, 0, 640, 480}, {16384, 1, 0, 240, 720, 0} };
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) {
        struct kz_image fit = kz_fit((struct kz_image){.w = 720, .h = 480}, known[i].w, known[i].h);
        assert(fit.x == known[i].x && fit.y == known[i].y && fit.w == known[i].tw && fit.h == known[i].th);
    }
    struct kz_image middle = kz_fit((struct kz_image){.w = 720, .h = 480, .detail = 1}, 3264, 3264);
    assert(middle.w == 720 && middle.h == 480 && !middle.x && !middle.y);
}

// The picture in `file` and `shown`, five times as wide as high, in a tile of the grid.
static void in_grid(void)
{
    static struct kz_decoder decoder;
    static uint32_t screen[720 * 480];
    const struct kz_image tile = kz_tile(0, 6);
    unsigned error = 0;
    memset(screen, 0xa5, sizeof screen);
    assert(kz_decode(&decoder, &card, &tile, screen));
    for (unsigned y = 0; y < 480; y++)
        for (unsigned x = 0; x < 720; x++) {
            uint32_t pixel = screen[y * 720 + x];
            unsigned left = x - tile.x, top = y - tile.y;
            if (left >= 162 || top >= 108) assert(pixel == 0xa5a5a5a5);
            else if (top < 38 || top >= 70) assert(pixel == 0xff000000);
            else {
                // At half the size, the nearest pixel of 240 x 48.
                unsigned from_x = (2 * left + 1) * 240 / 324, from_y = (2 * (top - 38) + 1) * 48 / 64;
                for (unsigned c = 0; c < 3; c++) {
                    int sum = 0;
                    for (unsigned i = 0; i < 4; i++) sum += shown[2 * from_y + i / 2][2 * from_x + i % 2][c];
                    error += (unsigned)abs(sum / 4 - (int)(pixel >> 8 * c & 255));
                }
            }
        }
    assert(error < 3 * 3 * 162 * 32);                       // colors blend at the edge
    const struct kz_image large = {.w = 720, .h = 480};
    assert(!kz_decode(&decoder, &card, &large, screen));    // it has too few pixels
}

// Compare the skipped regions with a full scan at the same native resolution.
// Include a partial last block, isolated lights, and a dark pixel in a white field.
static void film_regions(void)
{
    enum { WIDTH = 624, HEIGHT = 480, PITCH_PAIRS = WIDTH / 2 };
    static uint32_t image[HEIGHT * PITCH_PAIRS];
    static struct film full, sparse;
    film_start(&full, 400, 57, 100);
    film_start(&sparse, 400, 57, 100);
    for (unsigned y = 0; y < HEIGHT; y++)
        for (unsigned i = 0; i < PITCH_PAIRS; i++) {
            uint32_t p = y < 192 ? 0x8080ffffu : 0xa8808080u;
            if (y == 64 && i == 128) p = 0x8080cfd0u;
            if (y == 289 && (i == 15 || i == PITCH_PAIRS - 1)) p = 0x8080ffffu;
            if (y == 452 && i == 140) p = 0xff808080u;
            image[y * PITCH_PAIRS + i] = p;
        }
    film_protect(&sparse, image, PITCH_PAIRS, WIDTH, HEIGHT);
    assert((sparse.shield[0][0] & 2) && !(sparse.shield[0][3] & 2));
    for (unsigned i = 0; i < (WIDTH + FILM_BLOCK - 1) / FILM_BLOCK; i++) full.until[i] = HEIGHT;
    unsigned next = 0;
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (; next < HEIGHT && next <= y + FILM_AHEAD; next++) {
            const uint32_t *src = image + next * PITCH_PAIRS;
            film_source(&sparse, next, WIDTH, src, NULL, NULL);
            // Compute every emitter directly, bypassing both fast paths.
            for (unsigned i = 0; i < WIDTH; i++) {
                uint32_t pair = src[i / 2];
                int cr = (int)(pair >> 24) - 128;
                unsigned level = pair >> (8 * (i & 1)) & 255;
                full.source[next % FILM_ROWS][i] = full.light[level + (cr > 0 ? cr : 0)];
            }
        }
        film_line(&sparse, y, HEIGHT);
        film_line(&full, y, HEIGHT);
        if (y == 289) assert(sparse.runs == 2);
        if (y == 370) assert(!sparse.runs);
        uint32_t a[PITCH_PAIRS], b[PITCH_PAIRS];
        memcpy(a, image + y * PITCH_PAIRS, sizeof a);
        memcpy(b, a, sizeof b);
        film_packed(&sparse, a, y, WIDTH);
        film_packed(&full, b, y, WIDTH);
        assert(!memcmp(a, b, sizeof a));
    }
}

static void film_effects(void)
{
    static struct film f;
    uint32_t pairs[W / 2];
    int previous = 0;
    for (unsigned iso = 200; iso <= 6400; iso *= 2) {
        film_start(&f, iso, 57, 0);
        int sum = 0, energy = 0, changed = 0;
        int64_t fourth = 0;
        for (int y = 0; y < H; y++) {
            for (int i = 0; i < W / 2; i++) pairs[i] = 0x80808080u;
            film_packed(&f, pairs, y, W);
            for (int i = 0; i < W; i++) {
                assert(pairs[i / 2] >> 16 == 0x8080);
                int d = (int)(pairs[i / 2] >> (8 * (i & 1)) & 255) - 128;
                sum += d;
                energy += d * d;
                changed += d != 0;
                fourth += d * d * d * d;
            }
        }
        assert(abs(sum) < W * H / 8 && energy > previous);
        // The original sparse pattern had heavy tails and left seven pairs
        // out of eight untouched. Guard density and standardized fourth moment.
        assert(changed > W * H * 2 / 5 && changed <= W * H / 2);
        assert(fourth * W * H < 6LL * energy * energy);
        previous = energy;
    }
    // Alternating false color on a neutral edge. Never soften the luma edge.
    uint32_t edge[8][8];
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++)
            edge[y][x] = (y & 1 ? 0xc0400000u : 0x40c00000u) | (x < 4 ? 0x1010 : 0xf0f0);
    film_chroma(edge[0], 8, 16, 8, false);
    for (unsigned y = 2; y < 6; y++)
        for (unsigned x = 0; x < 8; x++)
            assert(edge[y][x] == (x < 4 ? 0x80801010u : 0x8080f0f0u));

    // Red and green bands at a JPEG boundary, both orientations. Each
    // block alone has uniform brightness. Keep both lumas and row padding.
    uint32_t seam[16][18];
    for (unsigned vertical = 0; vertical < 2; vertical++) {
        for (unsigned y = 0; y < 16; y++)
            for (unsigned x = 0; x < 18; x++) {
                unsigned k = vertical ? x : y;
                uint32_t tint = k == 7 ? 0xff000000u : k == 8 ? 0x00ff0000u : 0x80800000u;
                seam[y][x] = x >= 16 ? 0xface1234 : tint | (k < 8 ? 0x1820 : 0xefe0);
            }
        film_chroma(seam[0], 18, 32, 16, vertical);
        for (unsigned y = 0; y < 16; y++)
            for (unsigned x = 0; x < 18; x++) {
                unsigned k = vertical ? x : y;
                assert(seam[y][x] == (x >= 16 ? 0xface1234u : k < 8 ? 0x80801820u : 0x8080efe0u));
            }
    }
    // A real color stripe with no brightness edge must survive.
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) edge[y][x] = x == 3 ? 0xe0307070u : 0x40907070u;
    film_chroma(edge[0], 8, 16, 8, false);
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) assert(edge[y][x] == (x == 3 ? 0xe0307070u : 0x40907070u));

    // A bright half-plane beside a midtone. Sample through the middle of the
    // frame after the source ring has wrapped. Both encoders see the same halo.
    film_start(&f, 400, 57, 100);
    for (int i = 0; i < W / 2; i++) pairs[i] = i < W / 4 ? 0x8080ffffu : 0x80808080u;
    for (int y = 0; y <= 100; y++) {
        for (int j = y ? y + FILM_AHEAD : 0; j <= y + FILM_AHEAD; j++)
            film_source(&f, j, W, pairs, NULL, NULL);
        film_line(&f, y, 200);
    }
    for (int i = 0; i < W / 2; i++) pairs[i] = 0x80808080u;
    memset(luma, 0, sizeof luma);
    memset(blue, 0, sizeof blue);
    memset(red, 0, sizeof red);
    film_packed(&f, pairs, 100, W);
    film_planar(&f, luma[0], blue[0], red[0], 100, W);
    int rim = W / 4;
    assert(red[0][rim] > 55 && blue[0][rim] < 0);
    assert(red[0][rim] > red[0][rim + 6] && red[0][rim + 6] > red[0][rim + 16]);
    assert(red[0][rim + 18] > 0 && !red[0][rim + 32]);
    assert(!film_glow(144 * 100, 100, 255) && film_add(0xff00ff00, 0x01ff01ff) == 0xff00ff00);
    for (int i = 0; i < W / 2; i++) {
        assert(luma[0][i * 2] == 2 * ((int)(pairs[i] & 255) - 128));
        assert(luma[0][i * 2 + 1] == 2 * ((int)(pairs[i] >> 8 & 255) - 128));
        assert(blue[0][i] == 2 * ((int)(pairs[i] >> 16 & 255) - 128));
        assert(red[0][i] == 2 * ((int)(pairs[i] >> 24) - 128));
    }
    // A one-pixel lamp between preview samples must survive. Its position
    // moves exactly one sensor pixel, including across the 4:2:2 pair boundary.
    for (int x = 101; x <= 102; x++) {
        film_start(&f, 400, 57, 100);
        memset(luma, 0, sizeof luma);
        memset(red, 0, sizeof red);
        for (int y = 0; y < H; y++) {
            luma[0][x] = y == 32 ? 254 : 0;
            film_source(&f, y, W, NULL, luma[0], red[0]);
        }
        for (int y = 0; y <= 32; y++) film_line(&f, y, H);
        assert(f.rim.sum[FILM_GLOW + 1 + x] == 250 * FILM_RIM);
        assert(!f.rim.sum[FILM_GLOW + 1 + x - 1] && !f.rim.sum[FILM_GLOW + 1 + x + 1]);
        memset(blue, 0, sizeof blue);
        film_spill(&f, W, NULL, luma[0], blue[0], red[0]);
        assert(luma[0][x] > 0 && luma[0][x - 1] == luma[0][x + 1]);
        assert(!luma[0][x + FILM_RIM] && !luma[0][W - 1]);
    }
}

int test_photo(void)
{
    film_effects();
    film_regions();
    fitting();
    static struct kz_sites sites[36][3];
    static uint8_t curve[1024];
    static uint16_t lift[1024];
    const uint16_t gains[3] = {579, 302, 567};
    kz_xtrans_plan(sites, PITCH);

    // Smooth colors with a sharp edge, from black to more than white. The developed and
    // coded picture has to be the reference arithmetic's, for every look and dynamic range.
    double mean[LOOK_RANGES] = {0};
    for (unsigned n = 0; n < sizeof looks / sizeof *looks * LOOK_RANGES; n++) {
        unsigned look = n / LOOK_RANGES, stops = n % LOOK_RANGES;
        memset(file, 0xa5, sizeof file);
        for (int y = -EDGE; y < H + EDGE; y++)
            for (int x = -EDGE; x < W + EDGE; x++) {
                unsigned c = sensor_cfa[(y + EDGE) % 6][(x + EDGE) % 6];
                int v = c == 0 ? 28 * (x + EDGE) : c == 1 ? 80 * (y + EDGE) + 8 * (x + EDGE) : 13000 - 25 * (x + EDGE);
                if (x > 300 && y > 40) v /= 8;
                mosaic[y + EDGE][x + EDGE] = (uint16_t)(v < 0 ? 0 : v > 16380 ? 16380 : v);
            }
        file[0] = 0xff;
        file[1] = 0xd8;
        develop_start(&light, &looks[look], stops, gains);
        look_curve(&looks[look], curve);
        look_lift(look_lifts[stops], lift);
        uint8_t *end = develop(file + 2, file + sizeof file, 0);
        assert(end && end[-2] == 0xff && end[-1] == 0xd9 && *end == 0xa5);
        assert(opened(file, (unsigned)(end - file)) && jpeg.width == W && jpeg.height == H && jpeg.across == 2 && jpeg.down == 1);
        memset(shown, 0, sizeof shown);
        assert(kz_jpeg_draw(&jpeg, 0, 0, 0, W, H, draw, NULL));
        // A damaged table turns otherwise normal coefficients into impossible ones.
        assert(opened(file, (unsigned)(end - file)));
        for (unsigned i = 0; i < 64; i++) jpeg.table[jpeg.quant[0]][i] = 255;
        assert(!kz_jpeg_draw(&jpeg, 0, 0, 0, W, H, draw, NULL));
        double error = 0;
        for (unsigned y = 0; y < H; y++)
            for (unsigned x = 0; x < W; x++) {
                int rgb[3];
                kz_xtrans_rgb(sites[y % 6 * 6 + x % 6], &mosaic[y + EDGE][x + EDGE], gains, rgb);
                look_lifted(lift, rgb);
                uint32_t pixel = look_pixel(&looks[look], curve, rgb);
                mean[stops] += pixel >> 8 & 255;
                for (unsigned c = 0; c < 3; c++) error += abs(shown[y][x][c] - (int)(pixel >> 8 * c & 255));
            }
        // Silver has no color at all, not even from rounding.
        if (look == 5)
            for (unsigned y = 0; y < 8; y++)
                for (unsigned x = 0; x < W / 2; x++) assert(!blue[y][x] && !red[y][x]);
        error /= 3.0 * W * H;
        assert(error < 2.5);
        in_grid();
    }
    assert(mean[0] < mean[1] && mean[1] < mean[2]);     // the same mosaic, lifted

    // With as many stops less light everything up to the knee is the same, and what was all
    // white before is not.
    for (unsigned stops = 0; stops < LOOK_RANGES; stops++) {
        look_lift(look_lifts[stops], lift);
        for (int v = 0; v < 4096 << stops; v += 4 << stops) {
            int scene[3] = {v >> stops, v >> stops, v >> stops};
            look_lifted(lift, scene);
            if (v < 1024) assert(scene[0] == v && scene[1] == v && scene[2] == v);
            else if (stops) assert(scene[0] < 4095 && scene[0] <= v && scene[0] >= 1023);
        }
        int white[3] = {4095, 4095, 4095};
        look_lifted(lift, white);
        assert(white[0] >= 4080);
    }

    // The faster average of a color cell is the same one.
    srand(1);
    for (unsigned n = 0; n < 1000; n++) {
        int one[3], two[3];
        for (unsigned y = 0; y < 6; y++)
            for (unsigned x = 0; x < 6; x++) mosaic[y][x] = (uint16_t)(rand() % 16381);
        kz_xtrans_cell(mosaic[0], PITCH, 0, 0, gains, one);
        develop_cell(mosaic[0], PITCH, gains, two);
        assert(!memcmp(one, two, sizeof one));
    }

    // Noise at full contrast is the most a frame can hold. It never passes the end of the
    // memory, and coarser steps make it shorter.
    for (unsigned y = 0; y < H + 12; y++)
        for (unsigned x = 0; x < PITCH; x++) mosaic[y][x] = rand() & 1 ? 16380 : 0;
    unsigned before = sizeof file;
    for (unsigned coarse = 0; coarse <= KZ_ENCODE_COARSEST; coarse++) {
        const uint8_t *end = develop(file + 2, file + sizeof file, coarse);
        assert(end && end - file < before && opened(file, (unsigned)(end - file)));
        before = (unsigned)(end - file);
        assert(kz_jpeg_draw(&jpeg, 0, 0, 0, W, H, draw, NULL));
    }
    for (unsigned room = KZ_ENCODE_SLACK; room < before + KZ_ENCODE_SLACK; room += 4999) {
        memset(file + room, 0xa5, 64);
        develop(file + 2, file + room, 0);
        for (unsigned i = 0; i < 64; i++) assert(file[room + i] == 0xa5);
    }

    // The tags, with a thumbnail that is a JPEG of its own.
    const struct kz_dng photo = {{2744, 330000}, 800, 70, {579, 302, 567}, 2, 0, {.aperture = 0}, KZ_NATIVE};
    for (unsigned i = 0; i < sizeof preview; i++) preview[i] = (uint8_t)(i % 3 == 0 ? 200 : i % 3 == 1 ? 120 : 40);
    uint8_t *start = kz_photo_exif(file, file + sizeof file, &photo, preview, &encoder, luma[0]);
    assert(start && at(file, 4) == 0xe1ffd8ff && !memcmp(file + 6, "Exif\0\0II*", 10));
    assert(start - file == 4 + (file[4] << 8 | file[5]) && start - file >= 4096 && (start - file) % 16 == 2);
    kz_photo_date(file, "2026:12:24 10:30:00");
    const uint8_t *tiff = file + 12;
    unsigned directory = at(tiff + 4, 4), exif = 0, thumb = 0, thumb_bytes = 0;
    for (unsigned d = 0; d < 2; d++) {
        unsigned count = at(tiff + directory, 2);
        for (unsigned i = 0, last = 0; i < count; i++) {
            const uint8_t *tag = tiff + directory + 2 + 12 * i;
            assert(at(tag, 2) > last);
            last = at(tag, 2);
            if (last == 306) assert(!strcmp((const char *)tiff + at(tag + 8, 4), "2026:12:24 10:30:00"));
            if (last == 34665) exif = at(tag + 8, 4);
            if (last == 513) thumb = at(tag + 8, 4);
            if (last == 514) thumb_bytes = at(tag + 8, 4);
        }
        directory = at(tiff + directory + 2 + 12 * count, 4);
        assert(d ? !directory : directory > 0);
    }
    assert(exif && thumb && tiff + thumb + thumb_bytes <= start);
    assert(at(tiff + exif + 2, 2) == 33434 && at(tiff + at(tiff + exif + 10, 4), 4) == 2744);
    assert(at(tiff + exif, 2) == 11 && at(tiff + exif + 14, 2) == 34855 && at(tiff + exif + 22, 2) == 800);
    assert(opened(tiff + thumb, thumb_bytes) && jpeg.width == 160 && jpeg.height == 120);
    memset(shown, 0, sizeof shown);
    assert(kz_jpeg_draw(&jpeg, 0, 0, 0, 160, H, draw, NULL));
    assert(shown[2][80][0] < 8 && abs(shown[60][80][0] - 200) < 4 && abs(shown[60][80][1] - 120) < 4 && abs(shown[60][80][2] - 40) < 4);
    // And with the lens in them, nothing else moves.
    struct kz_dng with = photo;
    with.lens = (struct kz_glass){560, 350, 350, 350, {200, 200}, "XF35mmF2 R WR"};
    assert(kz_photo_exif(file, file + sizeof file, &with, preview, &encoder, luma[0]) == start);
    unsigned found = 0;
    for (unsigned i = 0, last = 0; i < 17; i++) {
        const uint8_t *tag = tiff + exif + 2 + 12 * i, *value = tiff + at(tag + 8, 4);
        assert(at(tag, 2) > last);
        last = at(tag, 2);
        found += (last == 33437 && at(value, 4) == 560) + (last == 37386 && at(value, 4) == 350) + (last == 41989 && at(tag + 8, 2) == 53) +
                 (last == 42034 && at(value + 24, 4) == 200) + (last == 42036 && !strcmp((const char *)value, "XF35mmF2 R WR"));
    }
    assert(at(tiff + exif, 2) == 17 && found == 5 && opened(tiff + thumb, thumb_bytes));
    assert(!kz_photo_exif(file, file + 1000, &photo, preview, &encoder, luma[0]));
    puts("PASS  Own JPEG: seven looks, noise, too little room, tags, thumbnail and other shapes (host)");
    return 0;
}
