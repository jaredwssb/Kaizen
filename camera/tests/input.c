#include "input.h"

#include <stdio.h>

int test_input(void)
{
    // Independent fixtures pin the intended meaning even if a catalog row moves.
    static const struct {
        uint32_t event;
        enum kz_control expected;
    } cases[] = {
        {49, KZ_QUICK_MENU}, {1, KZ_MENU_OK},    {9, KZ_DISP_BACK},
        {43, KZ_DIAL_LEFT},  {44, KZ_DIAL_RIGHT}, {42, KZ_DIAL_PRESS},
        {7, KZ_SHUTTER_HALF}, {8, KZ_SHUTTER_FULL},
        {2, KZ_UP}, {3, KZ_DOWN}, {11, KZ_PLAY},
        {0, KZ_UNMAPPED}, {6, KZ_UNMAPPED},  // idle and power
        {0x10031, KZ_UNMAPPED},               // never truncate to KEY_Q
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        enum kz_control actual = kz_xe2_control(cases[i].event);
        if (actual != cases[i].expected) {
            fprintf(stderr, "event %lu: expected %d, got %d\n",
                    (unsigned long)cases[i].event, cases[i].expected, actual);
            return 1;
        }
    }
    puts("PASS  X-E2 4.11 control translation (host)");
    return 0;
}
