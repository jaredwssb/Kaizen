#ifndef KZ_JPEG_H
#define KZ_JPEG_H
#include "baseline.h"
#include "../views.h"
#include "../xe2/xtrans.h"

struct kz_decoder {
    struct kz_stream stream;
    union {
        uint32_t pool[2048];                // Exif, a DNG's header or some of its rows
        struct kz_jpeg jpeg;
    };
    uint16_t x[720], y[480], row;           // what each pixel shows, and the next row to draw
    uint32_t *screen;
    const struct kz_image *tile;
    struct kz_image fit;                    // the part of it that the photo covers
    bool panel_order;
    struct kz_sites sites[36][3];           // for the mosaic of a DNG
    uint8_t curve[1024];
    uint16_t lift[1024];
};
// The most of the tile that a photo of w x h covers in its own shape, in the middle. A detail
// covers all of it.
struct kz_image kz_fit(struct kz_image tile, unsigned w, unsigned h);
// The same, and the rest of the tile gets this black.
struct kz_image kz_place(uint32_t *screen, const struct kz_image *tile, unsigned w, unsigned h, uint32_t black);
// Fixed 720 x 480 screen. Call in the media worker, never on the input path.
bool kz_decode(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
               uint32_t *screen);
// Something faster for a whole JPEG. It gets the stream at the start and draws all of the tile, or
// returns false.
typedef bool (*kz_draw_whole)(struct kz_decoder *d, struct kz_stream *s);
// Display the embedded preview first, then refine directly in 0xRRGGBBAA order.
bool kz_panel_photo(struct kz_decoder *d, struct kz_card *card, const struct kz_image *tile,
                    uint32_t *screen, void (*preview_ready)(void), kz_draw_whole whole);
#endif
