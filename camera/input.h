#ifndef KAIZEN_INPUT_H
#define KAIZEN_INPUT_H

#include <stdint.h>

// Identifying a control never consumes a press or changes camera state.
enum kz_control {
    KZ_UNMAPPED,
    KZ_QUICK_MENU,
    KZ_MENU_OK,
    KZ_DISP_BACK,
    KZ_DIAL_LEFT,
    KZ_DIAL_RIGHT,
    KZ_DIAL_PRESS,
    KZ_SHUTTER_HALF,
    KZ_SHUTTER_FULL,
    KZ_UP,
    KZ_DOWN,
    KZ_PLAY,
};

enum kz_control kz_xe2_control(uint32_t native_event);

#endif
