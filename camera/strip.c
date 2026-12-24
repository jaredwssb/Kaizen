#include "strip.h"

#define PANEL  0xed100e0cu
#define INK    0xff101010u
#define GOLD   0xff22daffu
#define WHITE  0xffffffffu
#define SILVER 0xffe0dfdeu
#define ALERT  0xff889dffu

enum { BORDER = 3, BADGE = 24 };
enum { NORMAL, APPLYING, FAILED };

_Static_assert(KZ_TILE_X >= BORDER && KZ_TILE_Y >= BORDER &&
               KZ_TILE_X + (KZ_RECIPE_COUNT - 1) * KZ_TILE_STEP +
                   KZ_THUMB_W + BORDER <= KZ_STRIP_W &&
               KZ_TILE_Y + KZ_THUMB_H + BORDER <= KZ_STRIP_H,
               "Tile bounds must fit the overlay");

// Kaizen's own looks, never firmware setting numbers. The X-E2's are in xe2/looks.py.
static const struct {
    const char *name, *detail;
} recipes[KZ_RECIPE_COUNT] = {
    {"Daylight",    "NATURAL COLOR"},
    {"Chrome",      "MUTED COLOR HARD TONE"},
    {"Golden Hour", "WARM LIGHT"},
    {"Alpine",      "VIVID COLOR"},
    {"Pastel",      "SOFT TONE PALE COLOR"},
    {"Silver",      "BLACK AND WHITE"},
    {"Amber",       "TONED BLACK AND WHITE"},
};

const char *kz_recipe_name(unsigned slot)
{
    return slot < KZ_RECIPE_COUNT ? recipes[slot].name : NULL;
}

// Original 5x7 capitals. Each byte is a row, high bit of the five on the left.
static const uint8_t glyphs['Z' - ' ' + 1][7] = {
    ['/' - ' '] = {1,1,2,4,8,16,16},
    ['0' - ' '] = {14,17,19,21,25,17,14},
    ['1' - ' '] = {4,12,4,4,4,4,14},
    ['2' - ' '] = {14,17,1,2,4,8,31},
    ['3' - ' '] = {30,1,1,14,1,1,30},
    ['4' - ' '] = {2,6,10,18,31,2,2},
    ['5' - ' '] = {31,16,16,30,1,1,30},
    ['6' - ' '] = {6,8,16,30,17,17,14},
    ['7' - ' '] = {31,1,2,4,8,8,8},
    ['8' - ' '] = {14,17,17,14,17,17,14},
    ['9' - ' '] = {14,17,17,15,1,2,12},
    ['A' - ' '] = {14,17,17,31,17,17,17},
    ['B' - ' '] = {30,17,17,30,17,17,30},
    ['C' - ' '] = {14,17,16,16,16,17,14},
    ['D' - ' '] = {30,17,17,17,17,17,30},
    ['E' - ' '] = {31,16,16,30,16,16,31},
    ['F' - ' '] = {31,16,16,30,16,16,16},
    ['G' - ' '] = {14,17,16,23,17,17,14},
    ['H' - ' '] = {17,17,17,31,17,17,17},
    ['I' - ' '] = {14,4,4,4,4,4,14},
    ['J' - ' '] = {7,2,2,2,2,18,12},
    ['K' - ' '] = {17,18,20,24,20,18,17},
    ['L' - ' '] = {16,16,16,16,16,16,31},
    ['M' - ' '] = {17,27,21,21,17,17,17},
    ['N' - ' '] = {17,25,25,21,19,19,17},
    ['O' - ' '] = {14,17,17,17,17,17,14},
    ['P' - ' '] = {30,17,17,30,16,16,16},
    ['Q' - ' '] = {14,17,17,17,21,18,13},
    ['R' - ' '] = {30,17,17,30,20,18,17},
    ['S' - ' '] = {15,16,16,14,1,1,30},
    ['T' - ' '] = {31,4,4,4,4,4,4},
    ['U' - ' '] = {17,17,17,17,17,17,14},
    ['V' - ' '] = {17,17,17,17,17,10,4},
    ['W' - ' '] = {17,17,17,21,21,21,10},
    ['X' - ' '] = {17,17,10,4,10,17,17},
    ['Y' - ' '] = {17,17,10,4,4,4,4},
    ['Z' - ' '] = {31,1,2,4,8,16,31},
};

struct brush {
    const struct kz_surface *surface;
    struct kz_strip *strip;
};

static void box(struct brush b, int x, int y, int w, int h, uint32_t color)
{
    b.strip->writes += w * h;
    for (int row = 0; row < h; row++) {
        uint32_t *dst = b.surface->pixels + (y + row) * b.surface->stride + x;
        for (int col = 0; col < w; col++)
            dst[col] = color;
    }
}

static void text(struct brush b, int x, int y, const char *s, int scale, uint32_t color)
{
    for (; *s && x + 5 * scale <= KZ_STRIP_W - KZ_TILE_X; s++, x += 6 * scale) {
        unsigned c = (unsigned char)*s;
        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
        if (c < ' ' || c > 'Z')
            continue;
        const uint8_t *rows = glyphs[c - ' '];
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (rows[row] & (16 >> col))
                    box(b, x + col * scale, y + row * scale, scale, scale, color);
    }
}

static void title(struct brush b, int slot, int status)
{
    const char *detail = status == FAILED ? "PREVIEW FAILED / OK RETRY" :
                         status == APPLYING ? "APPLYING" : recipes[slot].detail;
    int right = KZ_STRIP_W - KZ_TILE_X + 2;
    for (const char *c = detail; *c; c++)
        right -= 12;
    char label[] = {'C', (char)('1' + slot), 0};
    box(b, KZ_TILE_X, 16, 48, 34, GOLD);
    text(b, KZ_TILE_X + 8, 22, label, 3, INK);
    text(b, 80, 22, recipes[slot].name, 3, WHITE);
    text(b, right, 26, detail, 2, status == FAILED ? ALERT : SILVER);
}

static void tile(struct brush b, const uint32_t *image, int slot, bool selected,
                 bool saved, bool full, bool erase_check)
{
    const int x = KZ_TILE_X + slot * KZ_TILE_STEP, y = KZ_TILE_Y;
    const int w = KZ_THUMB_W, h = KZ_THUMB_H;
    uint32_t edge = selected ? GOLD : PANEL;
    uint32_t badge = selected ? GOLD : INK;
    uint32_t ink = selected ? INK : WHITE;
    box(b, x - BORDER, y - BORDER, w + 2 * BORDER, BORDER, edge);
    box(b, x - BORDER, y + h, w + 2 * BORDER, BORDER, edge);
    box(b, x - BORDER, y, BORDER, h, edge);
    box(b, x + w, y, BORDER, h, edge);

    // A dial step only changes the outline and badges. Restore a removed
    // checkmark directly from the thumbnail without reprocessing the photo.
    if (full || erase_check) {
        int first = full ? 0 : w - BADGE;
        int rows = full ? h : BADGE;
        for (int row = 0; row < rows; row++) {
            uint32_t *dst = b.surface->pixels + (y + row) * b.surface->stride + x;
            for (int col = first; col < w; col++)
                dst[col] = image[row * w + col];
        }
        b.strip->writes += rows * (w - first);
    }
    char label[] = {'C', (char)('1' + slot), 0};
    box(b, x, y, 31, BADGE, badge);
    text(b, x + 4, y + 5, label, 2, ink);
    if (saved) {
        int left = x + w - BADGE;
        box(b, left, y, BADGE, BADGE, badge);
        for (int i = 0; i < 5; i++)
            box(b, left + 4 + i, y + 11 + i, 3, 3, ink);
        for (int i = 1; i <= 10; i++)
            box(b, left + 8 + i, y + 15 - i, 3, 3, ink);
    }
}

bool kz_draw_strip(struct kz_strip *s, const struct kz_surface *out,
                   const struct kz_menu *menu, const struct kz_thumbnails *thumbs)
{
    if (!s || !out || !out->pixels || !menu || !thumbs ||
        menu->selected >= KZ_RECIPE_COUNT || menu->committed >= KZ_RECIPE_COUNT ||
        out->width < KZ_STRIP_W || out->height < KZ_STRIP_H || out->stride < out->width ||
        out->stride > (SIZE_MAX / sizeof(uint32_t) - KZ_STRIP_W) / (KZ_STRIP_H - 1) ||
        out->capacity < (KZ_STRIP_H - 1) * out->stride + KZ_STRIP_W)
        return false;

    struct brush b = {out, s};
    bool visible = menu->mode != KZ_SHOOTING;
    bool full = !s->valid || visible != s->visible;
    int status = menu->failed ? FAILED : menu->mode == KZ_CONFIRMING ? APPLYING : NORMAL;
    s->count = 0;
    s->writes = 0;
    if (full) {
        box(b, 0, 0, KZ_STRIP_W, KZ_STRIP_H, visible ? PANEL : 0);
        s->dirty[s->count++] = (struct kz_rect){0, 0, KZ_STRIP_W, KZ_STRIP_H};
    }
    if (visible && (full || s->selected != menu->selected || s->status != status)) {
        if (!full) {
            box(b, KZ_TILE_X, 16, KZ_STRIP_W - 2 * KZ_TILE_X, 34, PANEL);
            s->dirty[s->count++] = (struct kz_rect){KZ_TILE_X, 16, KZ_STRIP_W - 2 * KZ_TILE_X, 34};
        }
        title(b, menu->selected, status);
    }
    for (int i = 0; visible && i < KZ_RECIPE_COUNT; i++) {
        bool selected = i == menu->selected, saved = i == menu->committed;
        if (!full && selected == (i == s->selected) && saved == (i == s->committed))
            continue;
        tile(b, thumbs->slot[i], i, selected, saved, full, i == s->committed && !saved);
        if (!full)
            s->dirty[s->count++] = (struct kz_rect){
                KZ_TILE_X + i * KZ_TILE_STEP - BORDER, KZ_TILE_Y - BORDER,
                KZ_THUMB_W + 2 * BORDER, KZ_THUMB_H + 2 * BORDER
            };
    }
    s->selected = menu->selected;
    s->committed = menu->committed;
    s->visible = visible;
    s->status = status;
    s->valid = true;
    return true;
}
