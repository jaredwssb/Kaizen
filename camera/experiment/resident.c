// Emulator-only variant of the resident payload. No physical USB transport.
#define KZ_XE2_EMULATOR
// What this build may do. The emulator's does everything. The first starts on a camera go up one step at a time: see
// docs/first-start.md.
enum { MAY_LOOK = 1 /* nothing moves and the card stays as it is */, MAY_STORE /* photos with the electronic shutter */,
       MAY_SHUTTER /* the mechanical one, and the ultrasound against dust */, MAY_LENS /* its supplies and motors */ };
#ifndef KZ_MAY
#define KZ_MAY MAY_LENS
#endif
#include "../usb-dev/kaizen.c"
#include "../views.c"
#include "../media/card.c"
#include "../media/settings.c"
#include "../media/write.c"
#include "../media/dng.c"
#include "../media/jpeg.c"
#include "../media/baseline.c"
#include "../media/encode.c"
#include "../media/photo.c"
