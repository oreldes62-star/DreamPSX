#ifndef DREAMPSX_HW_PVR_H
#define DREAMPSX_HW_PVR_H
#include <stdbool.h>
#include "dreampsx/machine.h"

/* Rendu 3D des polygones PS1 par le PowerVR. */
bool hwpvr_init(void);                           /* initialise le PVR, une fois */
void hwpvr_attach(PsxMachine *m);                /* active la capture des primitives pour cette machine (a chaque jeu) */
void hwpvr_set_overlay(void (*draw)(void));      /* dessin par-dessus le jeu, dans la liste transparente (NULL = rien) */
uint32_t hwpvr_serial(void);
void hwpvr_allow_skip(bool on);                  /* emulation en retard : ne pas preparer une image sur deux des jeux a 60 images par seconde */
bool hwpvr_present(PsxMachine *m, const char *l0, const char *l1, const char *l2, const char *l3);
#endif
