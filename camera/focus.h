#ifndef KAIZEN_FOCUS_H
#define KAIZEN_FOCUS_H
// Looks for the place of the lens where the live picture is sharpest. First the lens goes fast while the
// pictures come, until they get worse again. Then it goes past the best place slowly, and
// back to it. The caller moves the lens and says how sharp each picture is, and where the lens was.
#include <stdbool.h>
#include <stdint.h>

enum { FOCUS_MOST = 96 };
struct focus {
    enum { FOCUS_OVER, FOCUS_LOOKS, FOCUS_NEARS, FOCUS_CLOSELY, FOCUS_SETTLES, FOCUS_CHECKS, FOCUS_RETURNS } state;
    int first, last, scan;              // the range, and units a second while it looks
    int start, end, past;               // where the lens was, where it goes, and the end of the slow part after that
    struct { bool now, looks; int to, speed; } go;      // for the caller, who clears `now`. Speed 0 is the fastest
    int at[FOCUS_MOST];
    uint32_t sharp[FOCUS_MOST], most, least;    // up to 2 ^ 28
    uint32_t kept;                      // how sharp it was in the end
    uint8_t count, best, skip, ends /* pictures to wait for */, worse;
    bool turned, again, found;
};

static inline uint32_t focus_divide(uint32_t a, uint32_t b)
{
    uint32_t q = 0;
    for (int i = 31; i >= 0; i--)
        if (b && a >> i >= b) {
            a -= b << i;
            q |= 1u << i;
        }
    return q;
}

// So many units between two pictures of the fast part: there are 54.6 of them a second.
static inline int focus_step(const struct focus *f) { return f->scan > 220 ? (int)focus_divide((uint32_t)f->scan, 55) : 4; }

static inline void focus_go(struct focus *f, int state, int to, int speed)
{
    to = to < f->first ? f->first : to > f->last ? f->last : to;
    f->state = state;
    f->go.now = true;
    f->go.looks = state == FOCUS_LOOKS || state == FOCUS_CLOSELY;
    f->go.to = f->end = to;
    f->go.speed = speed;
    f->count = f->best = f->ends = 0;
}

static inline void focus_begin(struct focus *f, int at, int first, int last, int scan)
{
    *f = (struct focus){ .first = first, .last = last, .scan = scan, .start = at, .least = 0xffffffff };
    focus_go(f, FOCUS_LOOKS, last - at > at - first ? last : first, scan);
}

// The top of a curve through the best picture and those beside it, each with a part of its neighbors.
static inline int focus_top(const struct focus *f)
{
    unsigned i = f->best;
    if (i < 2 || i + 3 > f->count) return f->at[i];
    uint32_t v[3];
    for (unsigned k = 0; k < 3; k++) v[k] = (f->sharp[i + k - 2] + 2 * f->sharp[i + k - 1] + f->sharp[i + k]) >> 2;
    if (v[1] <= v[0] && v[1] <= v[2]) return f->at[i];
    int step = f->at[i + 1] - f->at[i - 1];             // two of them
    bool back = (step < 0) != (v[2] < v[0]);
    uint32_t more = v[2] > v[0] ? v[2] - v[0] : v[0] - v[2], bend = 2 * v[1] - v[0] - v[2];
    uint32_t wide = (uint32_t)(step < 0 ? -step : step);
    while (more >> 16) more >>= 1, bend >>= 1;
    uint32_t off = focus_divide(wide * more, 4 * bend);
    if (off > wide / 2) off = wide / 2;
    return f->at[i] + (back ? -(int)off : (int)off);
}

// Slowly past the best place, from the side where the lens is. But if the range ends there, towards that end:
// at rest there, it can wait for a picture of it.
static inline void focus_closely(struct focus *f)
{
    int place = f->at[f->best], step = focus_step(f) * 3 / 2;
    if (f->at[f->count - 1] < f->at[0]) step = -step;
    if (place + step < f->first || place + step > f->last) step = -step;
    f->past = place - step;
    focus_go(f, FOCUS_NEARS, place + step, 0);
}

static inline void focus_fails(struct focus *f)
{
    f->found = false;
    focus_go(f, FOCUS_RETURNS, f->start, 0);
}

static inline bool focus_differs(const struct focus *f) { return f->most > f->least + f->least / 7; }

// The lens has passed the best place, or is at the end of this part.
static inline void focus_passed(struct focus *f, bool end)
{
    int step = focus_step(f);
    bool behind = f->best == 0;                         // what is best may lie on the other side
    if (f->state == FOCUS_CLOSELY) {
        int top = focus_top(f), some = step / 8;
        if (top <= f->first + some) top = f->first;     // there is nothing beyond
        if (top >= f->last - some) top = f->last;
        bool outside = behind || (end && f->best + 1 == f->count);
        if (outside && !f->again && top != f->first && top != f->last) {
            f->again = true;
            focus_closely(f);
        } else focus_go(f, FOCUS_SETTLES, top, 0);
    } else if (f->sharp[f->best] <= f->sharp[0] + f->sharp[0] / 8 && !f->turned) {
        f->turned = true;
        focus_go(f, FOCUS_LOOKS, f->end == f->first ? f->last : f->first, f->scan);
        f->most = 0;
        f->skip = 2;
    } else if (!focus_differs(f)) focus_fails(f);
    else focus_closely(f);
}

static inline void focus_picture(struct focus *f, int at, uint32_t sharp)
{
    if (f->go.now) return;                              // the lens is still on its way to something else
    if (f->skip) {                                      // taken before the lens was at rest, or turned
        f->skip--;
        if (f->state == FOCUS_LOOKS && sharp < f->least) f->least = sharp;
        return;
    }
    if (f->state == FOCUS_CHECKS) {
        f->kept = sharp;
        f->found = sharp >= f->most / 5 * 4;
        f->state = FOCUS_OVER;
        return;
    }
    if (f->state != FOCUS_LOOKS && f->state != FOCUS_CLOSELY) return;
    if (f->count == FOCUS_MOST) {
        if (f->ends) focus_passed(f, true);
        return;
    }
    if (!f->count || sharp > f->sharp[f->best]) f->best = f->count;
    if (sharp > f->most) f->most = sharp;
    if (sharp < f->least) f->least = sharp;
    f->at[f->count] = at;
    f->sharp[f->count++] = sharp;
    uint32_t best = f->sharp[f->best];
    if (f->count > f->best + 1u && best > f->least + f->least / 7 && sharp < best - best / 8 && sharp < best - (best - f->least) / 4)
        focus_passed(f, false);
    else if (f->ends && !--f->ends) focus_passed(f, true);
}

// The lens is where it was to go. If it just has not heard yet of another place, that does not count.
static inline void focus_rests(struct focus *f)
{
    if (f->go.now) return;
    switch (f->state) {
    case FOCUS_LOOKS:
    case FOCUS_CLOSELY:
        // Ready can precede the last picture by a frame. Include the endpoint
        // even on a long scan, or the fine pass can stop short of it.
        f->ends = 2;
        break;
    case FOCUS_NEARS:
        focus_go(f, FOCUS_CLOSELY, f->past, f->scan / 4);
        f->most = 0;
        f->skip = 2;
        break;
    case FOCUS_SETTLES:
        f->state = FOCUS_CHECKS;
        f->skip = 2;
        break;
    case FOCUS_RETURNS: f->state = FOCUS_OVER; break;
    default: break;
    }
}

// While the camera is to follow: true when the picture has not been as sharp for some time.
static inline bool focus_lost(struct focus *f, uint32_t sharp)
{
    f->worse = sharp < f->kept / 5 * 4 ? (uint8_t)(f->worse + 1) : 0;
    return f->worse > 2;
}
#endif
