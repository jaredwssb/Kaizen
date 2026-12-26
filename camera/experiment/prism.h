// Standalone emulator experiment. The live feed and the still pipeline are read-only here.
// Center the same fifth of each live image, rounded to keep Y Y Cb Cr pairs aligned.
enum { PRISM_EDGE = 3 };
struct prism_area { int width, height, top; };
static const struct prism_area prism_areas[] = {
    { 144, 96, (H - 96) / 2 },
    { 204, 136, (682 - 136) / 2 - (FINDER_H - H) },
};
static struct { const struct prism_area *area; unsigned shift, best, peak; uint32_t due, best_at; } prism;

static volatile uint32_t *prism_corner(struct ui *u, const struct prism_area *area)
{
    return u->panel + area->top * W + (W - area->width) / 2;
}

static unsigned prism_delta(int a, int b) { return a > b ? a - b : b - a; }

// Estimate edge width independently in short horizontal and vertical runs. A
// sharp edge makes most of its change in one step. Ignore flat runs, so a large
// expanse of sky cannot drown out a few useful edges. No lens data is needed.
static unsigned prism_shift(const volatile uint8_t *src, unsigned stride, const struct prism_area *area, uint32_t ms)
{
    unsigned edges = 0, narrow = 0;
    for (unsigned axis = 0; axis < 2; axis++) {
        unsigned across = axis ? area->height : area->width, along = axis ? area->width : area->height;
        for (unsigned row = 0; row < across; row += 3)
            for (unsigned col = 0; col + 8 < along; col += 3) {
                unsigned x = axis ? row : col, y = axis ? col : row;
                const volatile uint8_t *p = src + y * stride + (x / 2) * 4 + (x & 1);
                unsigned last = *p, low = last, high = last, biggest = 0;
                for (unsigned i = 0; i < 8; i++) {
                    p += axis ? stride : ((x + i) & 1) ? 3 : 1;
                    unsigned v = *p, step = prism_delta(v, last);
                    if (step > biggest) biggest = step;
                    if (v < low) low = v;
                    if (v > high) high = v;
                    last = v;
                }
                if (high - low < 20) continue;
                edges++;
                narrow += 5 * biggest >= 2 * (high - low);
            }
    }
    unsigned score = edges < 12 ? 0 : divide(100 * narrow, edges);
    TRACE(32) = score;
    TRACE(34) = edges;
    // On a soft subject the best detail can be below the usual threshold.
    // Accept a lower peak only after passing it and returning, never just
    // because the first frame was the best seen so far.
    if (!prism.area || ms - prism.best_at > 3000 || edges < 12)
        prism.best = prism.peak = 0;
    if (score >= prism.best) {
        prism.best = score;
        prism.best_at = ms;
    } else if (prism.best >= 55 && score + 12 < prism.best) prism.peak = prism.best;
    unsigned target = prism.peak ? prism.peak - 2 : 79;
    if (score >= target) return 0;
    return 9 - divide(score * 9, target);
}

static void prism_step(struct ui *u, const struct exposure *e, uint32_t ms)
{
    if (still.state > STILL_COUNTING) return; // never delay the shutter
    bool eye = finder_on();
    const struct prism_area *area = &prism_areas[eye];
    bool active = !u->prism_off && focus_mode() == FOCUS_BY_HAND && e->on && !finder_moves() &&
                  u->views.view == KZ_LIVE && u->menu.mode == KZ_SHOOTING && !u->opening;
    if (prism.area && (!active || prism.area != area)) {
        // Setup and Review own the usual panel. Clear the extra EVF rows in either case.
        volatile uint32_t *old = prism_corner(u, prism.area);
        for (int y = 0; y < prism.area->height; y++)
            if (u->views.view == KZ_LIVE || prism.area->top + y < 0)
                for (int x = 0; x < prism.area->width; x++) old[y * W + x] = 0;
        prism.area = NULL;
    }
    if (!active || (prism.area && (int32_t)(ms - prism.due) < 0)) return;
    prism.due = ms + 33;
    unsigned stride = live.line;
    const volatile uint8_t *src = e->picture + ((eye ? 682 : H) - area->height) / 2 * stride + stride / 2 - area->width;
    unsigned shift = prism_shift(src, stride, area, ms);
    TRACE(33) = shift;
    if (!shift && prism.area && !prism.shift) return; // sharp: the transparent center needs no refresh
    prism.area = area;
    prism.shift = shift;
    // Alternating triangular facets refract in opposite directions. Read the original
    // Y Y Cb Cr pairs, never the overlaid result. The panel takes R G B A.
    int d = (int)shift;
    for (int y = 0; y < area->height; y++) {
        volatile uint32_t *out = prism_corner(u, area) + y * W;
        for (int x = 0; x < area->width; x++) {
            if (x < PRISM_EDGE || x >= area->width - PRISM_EDGE || y < PRISM_EDGE || y >= area->height - PRISM_EDGE) {
                out[x] = 0xff;
            } else if (!shift) out[x] = 0;
            else {
                int a = x + ((y & 8) ? 4 : 0);
                int s = (a & 7) + (y & 7) < 8 ? d : -d;
                int dx = (a & 8) ? s : -s, dy = ((y & 8) ? s : -s) >> 1;
                int sx = x + dx;
                const volatile uint8_t *p = src + (y + dy) * (int)stride + (sx & ~1) * 2;
                int l = p[sx & 1], cb = p[2] - 128, cr = p[3] - 128;
                out[x] = look_byte(l + ((359 * cr) >> 8)) << 24 |
                         look_byte(l - ((88 * cb + 183 * cr) >> 8)) << 16 |
                         look_byte(l + ((454 * cb) >> 8)) << 8 | 255;
            }
        }
    }
    barrier();
}
