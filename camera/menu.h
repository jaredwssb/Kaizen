#ifndef KAIZEN_MENU_H
#define KAIZEN_MENU_H

#include "input.h"
#include "frame.h"

#include <stdbool.h>

enum kz_row { KZ_LOOK, KZ_ISO, KZ_DRIVE, KZ_FRAME, KZ_ROWS };
#ifdef KZ_FUJI_CAPTURE
enum { KZ_VISIBLE_ROWS = KZ_DRIVE + 1 };
#else
enum { KZ_VISIBLE_ROWS = KZ_ROWS };
#endif
enum { KZ_RECIPE_COUNT = 7, KZ_ISO_COUNT = 7 };
// What one press of the shutter button gives: a photo, photos until it is let go, or one after so many seconds.
enum { KZ_ONE, KZ_BURST, KZ_IN_2_S, KZ_IN_10_S, KZ_DRIVE_COUNT };
enum kz_menu_mode { KZ_SHOOTING, KZ_BROWSING, KZ_CONFIRMING };

// Zero-initialize for the first choice in every row. Choices are zero-based.
// Only looks need the service, which must start with applied == selected ==
// committed. Call from a single event loop.
struct kz_menu {
    uint32_t serial;
    enum kz_menu_mode mode;
    uint8_t row;                // The dial changes this one while the menu is open.
    uint8_t committed[KZ_ROWS]; // Last confirmed choices.
    uint8_t selected[KZ_ROWS];  // Latest dial positions, or committed after cancellation.
    uint8_t applied;            // Look of the last successful service completion.
    uint8_t target;             // Look, immutable while a request is in flight.
    bool busy;
    bool failed;
};

unsigned kz_row_count(unsigned row);

// Feed press edges and individual dial steps. False passes the input through,
// including shutter events that dismiss the menu. Only Q does anything while
// shooting: a dial is too easy to turn by accident.
bool kz_menu_press(struct kz_menu *menu, enum kz_control control);

// After each event or completion, take at most one request. A nonzero token
// requests applying menu->target. Complete it once, even after cancellation.
// Failure must leave the previous applied look intact.
uint32_t kz_menu_request(struct kz_menu *menu);
void kz_menu_complete(struct kz_menu *menu, uint32_t token, bool success);

#endif
