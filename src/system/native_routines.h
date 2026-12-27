#ifndef DREAMPSX_NATIVE_ROUTINES_H
#define DREAMPSX_NATIVE_ROUTINES_H
#include "dreampsx/native.h"
/* Routines natives, une par fonction ; memes arguments que psx_native_run. */
bool psx_native_crash2_strip(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high);
bool psx_native_crash2_scenery(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high);
bool psx_native_crash2_rain(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high);
#endif
