#ifndef KZ_JPEG_H
#define KZ_JPEG_H
#include "card.h"
#include "../views.h"
#include "../xe2/xtrans.h"

struct kz_decoder {
    struct kz_stream stream;
    uint32_t pool[2048];
    uint16_t x[720], y[480];
    uint32_t *screen;
    const struct kz_image *tile;
    bool panel_order;
    struct kz_sites sites[36][3];           // for the mosaic of a DNG
    uint8_t curve[1024];
};
// Fixed 720 x 480 screen. Call in the media worker, never on the input path.
bool kz_decode(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
               uint32_t *screen);
// Display the embedded preview first, then refine directly in 0xRRGGBBAA order.
bool kz_panel_photo(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
                    uint32_t *screen, void (*preview_ready)(void));
#endif
