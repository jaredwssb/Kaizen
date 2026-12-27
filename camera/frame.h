#ifndef KZ_FRAME_H
#define KZ_FRAME_H
#include <stdint.h>

// Zero is the original full picture, including on cards written before Frame.
enum { KZ_NATIVE, KZ_HALF, KZ_SQUARE, KZ_PANAVISION, KZ_XPAN, KZ_FRAMES };
struct kz_frame { uint16_t w, h; };
static inline struct kz_frame kz_frame(unsigned choice)
{
    // Nearest whole JPEG units (16 by 8), centered in the 4896 by 3264 image.
    static const struct kz_frame sizes[] = {
        {4896, 3264}, {2448, 3264}, {3264, 3264}, {4896, 2224}, {4896, 1808}
    };
    return sizes[choice < KZ_FRAMES ? choice : KZ_NATIVE];
}
#endif
