#include "input.h"
#include "xe2_keys.generated.h"

// X-E2 4.11 native scanner events. Do not interpret UI messages as scanner IDs.
enum kz_control kz_xe2_control(uint32_t native_event)
{
    switch (native_event) {
    case XE2_KEY_Q:          return KZ_QUICK_MENU;
    case XE2_KEY_OK:         return KZ_MENU_OK;
    case XE2_KEY_DISP_BACK:  return KZ_DISP_BACK;
    case XE2_KEY_CMDL_LEFT:  return KZ_DIAL_LEFT;
    case XE2_KEY_CMDL_RIGHT: return KZ_DIAL_RIGHT;
    case XE2_KEY_CMDL_PUSH:  return KZ_DIAL_PRESS;
    case XE2_KEY_S1:         return KZ_SHUTTER_HALF;
    case XE2_KEY_S2:         return KZ_SHUTTER_FULL;
    case XE2_KEY_UP:         return KZ_UP;
    case XE2_KEY_DOWN:       return KZ_DOWN;
    case XE2_KEY_PLAY:       return KZ_PLAY;
    default:                 return KZ_UNMAPPED;
    }
}
