#ifndef KZ_PREFERENCES_H
#define KZ_PREFERENCES_H
#include "views.h"

// Two independently writable words on the simulated board. Each record
// holds a version tag, generation, settings and a complemented copy.
struct kz_store { uint32_t slot[2]; };
bool kz_restore(const struct kz_store *store, struct kz_preferences *p);
unsigned kz_save(struct kz_store *store, struct kz_preferences p);
#endif
