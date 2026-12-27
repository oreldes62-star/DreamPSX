#ifndef DREAMPSX_NATIVE_H
#define DREAMPSX_NATIVE_H
#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/machine.h"

/* Routines de jeu remplacees par du code natif. Une routine n'est reconnue que si tout son code en memoire a l'empreinte attendue ; un autre jeu, ou une
 * autre version, suit le chemin ordinaire. Le resultat est le meme que celui du code d'origine : registres, memoire, GTE et duree
 * (tools/native_compare.c). */
#define PSX_NATIVE_SPANS 4u
typedef struct { uint32_t from, to; } PsxNativeSpan;
typedef struct {
    uint32_t pc;                /* entree de la routine */
    const PsxNativeSpan *span;  /* son code, en PSX_NATIVE_SPANS morceaux au plus (from = 0 : fin) */
    unsigned kind;
} PsxNative;

/* pc est-il l'entree d'une routine connue ? Compare l'empreinte du code entier. */
bool psx_native_find(const PsxMachine *machine, uint32_t pc, PsxNative *found);
/* Execute la routine d'un trait. Faux : cas imprevu, rien n'a change, le code d'origine doit s'en charger. Vrai : tout l'etat est celui de la sortie (*pc : retour a
 * l'appelant, suite du code, ou l'entree elle-meme quand une longue boucle rend la main). [*low, *high) : octets de RAM ecrits par la routine hors de ses tables. */
bool psx_native_run(PsxMachine *machine, const PsxNative *native, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high);
#endif
