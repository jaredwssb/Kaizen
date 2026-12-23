#ifndef KAIZEN_MENU_H
#define KAIZEN_MENU_H

#include "input.h"

#include <stdbool.h>

enum { KZ_RECIPE_COUNT = 7 };
enum kz_menu_mode { KZ_SHOOTING, KZ_BROWSING, KZ_CONFIRMING };

// Zero-initialize for C1. Slots are zero-based. The service must start with
// applied == selected == committed. Call from a single event loop.
struct kz_menu {
    uint32_t serial;
    enum kz_menu_mode mode;
    uint8_t committed;  // Last confirmed recipe.
    uint8_t selected;   // Latest dial position, or committed after cancellation.
    uint8_t applied;    // Last successful service completion.
    uint8_t target;     // Immutable while a request is in flight.
    bool busy;
    bool failed;
};

// Feed press edges and individual dial steps. False passes the input through,
// including shutter events that dismiss the menu.
bool kz_menu_press(struct kz_menu *menu, enum kz_control control);

// After each event or completion, take at most one request. A nonzero token
// requests applying menu->target. Complete it once, even after cancellation.
// Failure must leave the previous applied recipe intact.
uint32_t kz_menu_request(struct kz_menu *menu);
void kz_menu_complete(struct kz_menu *menu, uint32_t token, bool success);

#endif
