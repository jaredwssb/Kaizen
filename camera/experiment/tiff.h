// Single-strip, little-endian RGB TIFF for both ARM capture experiments.
// The directory and pixel bytes share one buffer. Only publish complete files.
enum {
    ENTRIES = 14, BITS = 8 + 2 + ENTRIES * 12 + 4,
    DPI = BITS + 6, SOFTWARE = DPI + 8, PIXELS = SOFTWARE + 8,
    TIFF_BYTES = PIXELS + 3 * WIDTH * HEIGHT
};
static void put16(uint8_t *p, uint16_t x)
{
    p[0] = (uint8_t)x;
    p[1] = (uint8_t)(x >> 8);
}

static void put32(uint8_t *p, uint32_t x)
{
    put16(p, (uint16_t)x);
    put16(p + 2, (uint16_t)(x >> 16));
}

static void tiff_header(uint8_t *file)
{
    enum { ASCII = 2, SHORT = 3, LONG = 4, RATIONAL = 5 };
    static const struct { uint16_t tag, type, count; uint32_t value; } tags[] = {
        {256, LONG, 1, WIDTH}, {257, LONG, 1, HEIGHT}, {258, SHORT, 3, BITS},
        {259, SHORT, 1, 1}, {262, SHORT, 1, 2}, {273, LONG, 1, PIXELS},
        {277, SHORT, 1, 3}, {278, LONG, 1, HEIGHT}, {279, LONG, 1, TIFF_BYTES - PIXELS},
        {282, RATIONAL, 1, DPI}, {283, RATIONAL, 1, DPI}, {284, SHORT, 1, 1},
        {296, SHORT, 1, 2}, {305, ASCII, 7, SOFTWARE}
    };
    _Static_assert(sizeof tags / sizeof *tags == ENTRIES, "directory size");
    file[0] = file[1] = 'I';
    put16(file + 2, 42);
    put32(file + 4, 8);
    put16(file + 8, ENTRIES);
    for (unsigned i = 0; i < ENTRIES; i++) {
        uint8_t *p = file + 10 + 12 * i;
        put16(p, tags[i].tag);
        put16(p + 2, tags[i].type);
        put32(p + 4, tags[i].count);
        put32(p + 8, tags[i].value);
    }
    put32(file + BITS - 4, 0);
    for (unsigned i = 0; i < 3; i++) put16(file + BITS + 2 * i, 8);
    put32(file + DPI, 72);
    put32(file + DPI + 4, 1);
    for (unsigned i = 0; i < 8; i++) file[SOFTWARE + i] = "Kaizen\0"[i];
}

// The first output pixel in each crop is on phase (0,2). The row
// pointer skips the optical margin and includes two neighbors per side.
static void develop_tiff_row(uint8_t *file, unsigned y, const uint16_t *row,
                             const struct kz_sites plan[36][3], unsigned slot, const uint8_t *curve,
                             const uint16_t *lift)
{
    uint8_t *out = file + PIXELS + y * WIDTH * 3;
    for (unsigned x = 0; x < WIDTH; x++) {
        int rgb[3];
        kz_xtrans_rgb(plan[(y + 2) % 6 * 6 + x % 6], row + x, kz_daylight, rgb);
        look_lifted(lift, rgb);
        uint32_t pixel = look_pixel(&looks[slot], curve, rgb);
        for (unsigned j = 0; j < 3; j++) *out++ = (uint8_t)(pixel >> (8 * j));
    }
}
