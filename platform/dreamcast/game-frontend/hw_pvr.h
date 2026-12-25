#ifndef DREAMPSX_HW_PVR_H
#define DREAMPSX_HW_PVR_H
#include <stdbool.h>
#include "dreampsx/machine.h"

/* Rendu 3D des polygones PS1 par le PowerVR. */
bool hwpvr_init(PsxMachine *m);                 /* initialise le PVR et active la capture des primitives */
uint32_t hwpvr_serial(void);
bool hwpvr_present(PsxMachine *m, const char *l0, const char *l1, const char *l2, const char *l3);
#endif
