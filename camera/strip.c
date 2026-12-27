#include "views.h"
#include "type/type.h"

// One typeface at one size, on one set of columns. Black, white and gray, and
// orange only for what is on trial and not kept yet, or has gone wrong. Green says that the picture is in focus.
enum { FIRST_LINE = 43, MIDDLE_LINE = 90, LAST_LINE = KZ_STRIP_H - KZ_MARGIN }; // Baselines.
enum { BAR_Y = 118, BAR_H = 4 };
enum { FADE_Y = 64, FADE_H = 48, SHADE = 144 }; // Behind the shooting line, for bright pictures.
enum { NORMAL, APPLYING, FAILED };

_Static_assert(KZ_CELL_X + (KZ_RECIPE_COUNT - 1) * KZ_CELL_STEP + KZ_CELL_W == KZ_STRIP_W - KZ_MARGIN &&
               KZ_CELL_Y + KZ_THUMB_H < BAR_Y, "The columns end at the margin");

#define BLACK 0xff000000u
#define WHITE 0xff, 0xff, 0xff
#define GRAY 0x8e, 0x8e, 0x8e
#define ORANGE 0xff, 0x6a, 0x13
#define GREEN 0x4c, 0xd9, 0x64
// The color of ink that covers k fifteenths of a pixel, over black with opacity a.
#define OPACITY(a, k) ((a) + (255 - (a)) * (k) / 15)
#define PART(v, a, k) ((uint32_t)((v) * (k) * 17 / (OPACITY(a, k) ? OPACITY(a, k) : 1)))
#define MIX(r, g, b, a, k) ((uint32_t)OPACITY(a, k) << 24 | PART(b, a, k) << 16 | PART(g, a, k) << 8 | PART(r, a, k))
#define INK(...) INK_(__VA_ARGS__)
#define INK_(r, g, b, a) { MIX(r,g,b,a,0), MIX(r,g,b,a,1), MIX(r,g,b,a,2), MIX(r,g,b,a,3), MIX(r,g,b,a,4), \
    MIX(r,g,b,a,5), MIX(r,g,b,a,6), MIX(r,g,b,a,7), MIX(r,g,b,a,8), MIX(r,g,b,a,9), MIX(r,g,b,a,10), \
    MIX(r,g,b,a,11), MIX(r,g,b,a,12), MIX(r,g,b,a,13), MIX(r,g,b,a,14), MIX(r,g,b,a,15) }
static const uint32_t white[16] = INK(WHITE, 255), gray[16] = INK(GRAY, 255), orange[16] = INK(ORANGE, 255);
static const uint32_t white_on_picture[16] = INK(WHITE, SHADE), orange_on_picture[16] = INK(ORANGE, SHADE),
                      green_on_picture[16] = INK(GREEN, SHADE);

// Kaizen's own looks, never firmware setting numbers. The X-E2's are in xe2/looks.py.
static const char *const choices[KZ_ROWS][KZ_RECIPE_COUNT] = {
    {"Daylight", "Chrome", "Golden Hour", "Alpine", "Pastel", "Silver", "Amber"},
    {"Auto", "200", "400", "800", "1600", "3200", "6400"},
    {"One", "Burst", "2 s", "10 s"},
    {"Native", "Half-frame", "Square", "Super Panavision", "X-Pan"},
};
static const char *const row_names[KZ_ROWS] = {"Look", "ISO", "Drive", "Frame"};
static const char *const speeds[KZ_SPEED_COUNT] = {
    "", "B", "T", "1/4", "1/8", "1/15", "1/30", "1/60", "1/125", "1/180", "1/250", "1/500",
    "1/1000", "1/2000", "1/4000", "A"
};
static const char *const notices[KZ_NOTICE_COUNT] = {"", "Photo not taken", "Photo not saved", "RAW not saved", "Battery low", "Card not erased",
                                                   "Not in focus", "In focus"};
static const char *const stops[10] = {"", "0.3", "0.7", "1", "1.3", "1.7", "2", "2.3", "2.7", "3"};

const char *kz_choice_name(unsigned row, unsigned choice)
{
    return choice < kz_row_count(row) ? choices[row][choice] : NULL;
}

// The pixels may be anything as far as the compiler knows, so the loops below keep what they
// need for each pixel to themselves.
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

static const struct glyph *glyph(char c)
{
    return &type_glyphs[c >= ' ' && c <= 'z' ? c - ' ' : 0];
}

static int width(const char *s)
{
    int w = 0;
    for (; *s; s++)
        w += glyph(*s)->advance;
    return w;
}

// Returns where the next text would go.
static int text(struct brush b, int x, int baseline, const char *s, const uint32_t ink[16])
{
    for (; *s; s++) {
        const struct glyph *g = glyph(*s);
        const uint8_t *dots = type_dots + g->at;
        const int w = g->w, h = g->h;
        uint32_t written = 0;
        if (x + g->left < 0 || x + g->left + w > KZ_STRIP_W)
            break;
        for (int row = 0, at = 0; row < h; row++) {
            uint32_t *dst = b.surface->pixels + (baseline + g->top + row) * b.surface->stride + x + g->left;
            for (int col = 0; col < w; col++, at++) {
                int cover = dots[at >> 1] >> (at & 1 ? 4 : 0) & 15;
                if (cover) {
                    dst[col] = ink[cover];
                    written++;
                }
            }
        }
        b.strip->writes += written;
        x += g->advance;
    }
    return x;
}

static char *decimal(char end[6], unsigned value)
{
    char *p = end + 5;
    *p = 0;
    do {
        *--p = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    return p;
}

// The speed, or how long the shutter has been open so far.
static struct kz_rect speed(struct brush b, const struct kz_dials *dials)
{
    const struct kz_rect r = {KZ_MARGIN, FADE_Y + FADE_H, KZ_CELL_X - KZ_MARGIN, KZ_STRIP_H - FADE_Y - FADE_H};
    char digits[6];
    box(b, r.x, r.y, r.w, r.h, (uint32_t)SHADE << 24);
    if (b.strip->seconds)
        text(b, text(b, r.x, LAST_LINE, decimal(digits, b.strip->seconds), white_on_picture), LAST_LINE, " s", white_on_picture);
    else
        text(b, r.x, LAST_LINE, speeds[dials->speed], white_on_picture);
    return r;
}

// Only what is set, at the bottom of the picture: nothing for a compensation of
// zero or for one photo at a time. The aperture takes a column if the lens tells it.
static void shooting(struct brush b, const struct kz_menu *m, const struct kz_dials *dials, int status)
{
    const char *look = choices[KZ_LOOK][m->committed[KZ_LOOK]];
    int thirds = dials->compensation, x = KZ_CELL_X;
    box(b, 0, 0, KZ_STRIP_W, FADE_Y, 0);
    for (int i = 0; i < FADE_H; i++)
        box(b, 0, FADE_Y + i, KZ_STRIP_W, 1, (uint32_t)(SHADE / FADE_H * i) << 24);
    box(b, 0, FADE_Y + FADE_H, KZ_STRIP_W, KZ_STRIP_H - FADE_Y - FADE_H, (uint32_t)SHADE << 24);
    if (b.strip->notice)
        text(b, KZ_MARGIN, MIDDLE_LINE, notices[b.strip->notice],
             b.strip->notice == KZ_IN_FOCUS ? green_on_picture : orange_on_picture);
    else if (b.strip->saving)
        text(b, KZ_MARGIN, MIDDLE_LINE, b.strip->saving == KZ_ERASING ? "Erasing card" : "Saving", white_on_picture);
    speed(b, dials);
    if (dials->aperture) {
        unsigned tenths = (dials->aperture + 5) / 10;
        char digits[6];
        int end = text(b, text(b, x, LAST_LINE, "F", white_on_picture), LAST_LINE, decimal(digits, tenths / 10), white_on_picture);
        if (tenths % 10 && tenths < 100)
            text(b, text(b, end, LAST_LINE, ".", white_on_picture), LAST_LINE, decimal(digits, tenths % 10), white_on_picture);
        x += KZ_CELL_STEP;
    }
    const int iso = x + KZ_CELL_STEP;
    if (thirds)
        x = text(b, x, LAST_LINE, thirds < 0 ? "-" : "+", white_on_picture);
    text(b, x, LAST_LINE, stops[thirds < 0 ? -thirds : thirds], white_on_picture);
    x = text(b, iso, LAST_LINE, row_names[KZ_ISO], white_on_picture);
    text(b, x + glyph(' ')->advance, LAST_LINE, choices[KZ_ISO][m->committed[KZ_ISO]], white_on_picture);
    if (m->committed[KZ_DRIVE])
        text(b, iso + 2 * KZ_CELL_STEP, LAST_LINE, choices[KZ_DRIVE][m->committed[KZ_DRIVE]],
             white_on_picture);
    text(b, KZ_STRIP_W - KZ_MARGIN - width(look), LAST_LINE, look,
         status == FAILED ? orange_on_picture : white_on_picture);
}

// The name of the look, which its picture cannot say. Numbers name themselves.
static struct kz_rect name(struct brush b, const struct kz_menu *m, int status)
{
    const struct kz_rect r = {KZ_CELL_X, KZ_MARGIN - 4, KZ_STRIP_W - KZ_MARGIN - KZ_CELL_X, 32};
    const char *message = status == FAILED ? "Not applied" : status == APPLYING ? "Applying" : "";
    box(b, r.x, r.y, r.w, r.h, BLACK);
    text(b, r.x, FIRST_LINE, choices[KZ_LOOK][m->selected[KZ_LOOK]], white);
    text(b, r.x + r.w - width(message), FIRST_LINE, message, status == FAILED ? orange : gray);
    return r;
}

// A white bar marks the choice that is kept, an orange one the choice on trial.
static struct kz_rect cell(struct brush b, const struct kz_menu *m, const struct kz_thumbnails *thumbs, int i)
{
    const struct kz_rect r = {KZ_CELL_X + i * KZ_CELL_STEP, KZ_CELL_Y, KZ_CELL_W, BAR_Y + BAR_H - KZ_CELL_Y};
    bool selected = i == m->selected[m->row], kept = i == m->committed[m->row];
    if (m->row == KZ_LOOK) {
        const uint32_t *image = thumbs->slot[i];
        for (int row = 0; row < KZ_THUMB_H; row++) {
            uint32_t *dst = b.surface->pixels + (r.y + row) * b.surface->stride + r.x;
            for (int col = 0; col < KZ_THUMB_W; col++)
                dst[col] = *image++;
        }
        b.strip->writes += KZ_THUMB_W * KZ_THUMB_H;
        box(b, r.x, r.y + KZ_THUMB_H, r.w, r.h - KZ_THUMB_H, BLACK);
    } else {
        box(b, r.x, r.y, r.w, r.h, BLACK);
        if (m->row == KZ_FRAME) {
            static const struct kz_frame icons[] = {{54, 36}, {30, 40}, {38, 38}, {62, 28}, {66, 24}};
            int w = icons[i].w, h = icons[i].h, x = r.x + (r.w - w) / 2, y = r.y + (KZ_THUMB_H - h) / 2;
            box(b, x, y, w, h, selected ? white[15] : gray[15]);
            box(b, x + 3, y + 3, w - 6, h - 6, BLACK);
        } else text(b, r.x, MIDDLE_LINE, choices[m->row][i], selected ? white : gray);
    }
    if (selected || kept)
        box(b, r.x, BAR_Y, r.w, BAR_H, kept ? white[15] : orange[15]);
    return r;
}

static bool differ(const uint8_t *a, const uint8_t *b)
{
    for (int i = 0; i < KZ_ROWS; i++)
        if (a[i] != b[i])
            return true;
    return false;
}

bool kz_draw_strip(struct kz_strip *s, const struct kz_surface *out, const struct kz_menu *m,
                   const struct kz_dials *dials, const struct kz_thumbnails *thumbs)
{
    if (!s || !out || !out->pixels || !m || !dials || !thumbs || m->row >= KZ_ROWS ||
        s->notice >= KZ_NOTICE_COUNT || dials->speed >= KZ_SPEED_COUNT || dials->compensation < -9 || dials->compensation > 9 ||
        out->width < KZ_STRIP_W || out->height < KZ_STRIP_H || out->stride < out->width ||
        out->stride > (SIZE_MAX / sizeof(uint32_t) - KZ_STRIP_W) / (KZ_STRIP_H - 1) ||
        out->capacity < (KZ_STRIP_H - 1) * out->stride + KZ_STRIP_W)
        return false;
    for (unsigned i = 0; i < KZ_ROWS; i++)
        if (m->selected[i] >= kz_row_count(i) || m->committed[i] >= kz_row_count(i))
            return false;

#ifdef KZ_FUJI_CAPTURE
    static const int lines[] = {FIRST_LINE, MIDDLE_LINE, LAST_LINE};
#else
    static const int lines[] = {34, 68, 102, LAST_LINE};
#endif
    struct brush b = {out, s};
    bool open = m->mode != KZ_SHOOTING, full = !s->valid || open != s->open;
    int status = m->failed ? FAILED : m->mode == KZ_CONFIRMING ? APPLYING : NORMAL;
    s->count = 0;
    s->writes = 0;
    if (!open) {
        full = full || differ(s->committed, m->committed) || s->status != status ||
               s->noticed != s->notice || !s->waited != !s->saving || s->dials.compensation != dials->compensation ||
               s->dials.aperture != dials->aperture;
        if (full)
            shooting(b, m, dials, status);
        else if (s->dials.speed != dials->speed || s->counted != s->seconds)
            s->dirty[s->count++] = speed(b, dials);
    } else if (full || s->row != m->row) {
        full = true;
        box(b, 0, 0, KZ_STRIP_W, KZ_STRIP_H, BLACK);
        for (int i = 0; i < KZ_VISIBLE_ROWS; i++)
            text(b, KZ_MARGIN, lines[i], row_names[i], i == m->row ? white : gray);
        if (m->row == KZ_LOOK)
            name(b, m, status);
        for (unsigned i = 0; i < kz_row_count(m->row); i++)
            cell(b, m, thumbs, i);
    } else {
        unsigned row = m->row;
        if (row == KZ_LOOK && (s->selected[row] != m->selected[row] || s->status != status))
            s->dirty[s->count++] = name(b, m, status);
        for (unsigned i = 0; i < kz_row_count(row); i++)
            if ((i == s->selected[row]) != (i == m->selected[row]) ||
                (i == s->committed[row]) != (i == m->committed[row]))
                s->dirty[s->count++] = cell(b, m, thumbs, i);
    }
    if (full)
        s->dirty[s->count++] = (struct kz_rect){0, 0, KZ_STRIP_W, KZ_STRIP_H};
    for (int i = 0; i < KZ_ROWS; i++) {
        s->selected[i] = m->selected[i];
        s->committed[i] = m->committed[i];
    }
    s->dials = *dials;
    s->counted = s->seconds;
    s->row = m->row;
    s->open = open;
    s->status = status;
    s->noticed = s->notice;
    s->waited = s->saving;
    s->valid = true;
    return true;
}

// Full-screen views reuse the strip's glyphs and straight-alpha pixel format.
// The caller clears the display to black and supplies the requested pictures.
bool kz_draw_view(const struct kz_views *v, const struct kz_surface *out)
{
    if (!v || !out || !out->pixels || out->width != KZ_STRIP_W || out->height != KZ_DISPLAY_H ||
        out->stride < out->width || out->stride > out->capacity / KZ_DISPLAY_H || v->view == KZ_LIVE)
        return false;
    struct kz_strip scratch;
    scratch.writes = 0;
    struct brush b = {out, &scratch};
    if (v->view == KZ_SETUP) {
        static const char *const names[KZ_SET_LINES] = {
            "Files", "Screen brightness", "Format card", "Connect to app", "About"};
        static const char *const files[] = {"JPEG", "RAW", "RAW + JPEG"};
        static const char *const levels[] = {"-2", "-1", "Normal", "+1", "+2"};
        if (v->trial.files > 2 || v->trial.brightness < -2 || v->trial.brightness > 2 || v->line >= KZ_SET_LINES)
            return false;
        const char *values[KZ_SET_LINES] = {files[v->trial.files], levels[v->trial.brightness + 2],
                                            !v->erases ? "Unavailable" : v->erase ? "Erase all" : "Keep photos", "Unavailable", "Kaizen"};
        text(b, 24, 50, "Setup", white);
        for (int i = 0; i < KZ_SET_LINES; i++) {
            int y = 130 + 64 * i;
            bool changed = (i == KZ_SET_FILES && v->trial.files != v->kept.files) ||
                           (i == KZ_SET_BRIGHTNESS && v->trial.brightness != v->kept.brightness) ||
                           (i == KZ_SET_FORMAT && v->erase);
            const uint32_t *ink = i == v->line ? white : gray;
            text(b, 24, y, names[i], ink);
            text(b, 696 - width(values[i]), y, values[i], changed ? orange : ink);
            if (i == v->line) box(b, 24, y + 10, width(names[i]), 4, 0xffffffffu);
        }
    } else if (v->view == KZ_INFO) {
        text(b, 24, 50, "About", white);
        text(b, 24, 208, "Kaizen", white);
        text(b, 24, 256, "Fujifilm X-E2  /  4.11", gray);
        char digits[6];
        for (int i = 0, x = 24; v->reports && i < KZ_REPORT; i++)
            x = text(b, i ? text(b, x, 456, " / ", gray) : x, 456, decimal(digits, v->report[i]), gray);
    } else if (v->error || !v->count) {
        const char *msg = v->error == KZ_CARD_FAILED ? "Cannot read card" :
                          v->error == KZ_PHOTO_FAILED ? "Cannot read photo" : "No photos";
        text(b, (720 - width(msg)) / 2, 248, msg, white);
    } else if (v->view == KZ_GRID) {
        struct kz_image selected;
        if (v->index >= v->count) return false;
        selected = kz_tile(v->index, v->index % KZ_PAGE);
        box(b, selected.x, selected.y + selected.h + 3, selected.w, 4, 0xffffffffu);
        char buf[6];
        int x = text(b, 24, 456, decimal(buf, v->index + 1u), white);
        x = text(b, x, 456, " / ", gray);
        text(b, x, 456, decimal(buf, v->count), gray);
    }
    return true;
}
