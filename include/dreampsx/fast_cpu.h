#ifndef DREAMPSX_FAST_CPU_H
#define DREAMPSX_FAST_CPU_H

#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/machine.h"

/* Mode rapide : interpreteur R3000A pour la vitesse, a cote du coeur precis (cpu.c / machine.c).
 *
 * Principe : les instructions courantes (calcul, branchements, acces a la RAM, au scratchpad et au BIOS) sont
 * executees ici directement. Tout le reste (COP0, GTE, exceptions, acces aux registres materiels, cas rares)
 * est confie, une instruction a la fois, au coeur precis (psx_machine_step), donc avec exactement sa semantique.
 * Les peripheriques (timers, GPU, DMA, CD, SPU) avancent par lots de plusieurs cycles, pas a chaque instruction.
 *
 * Compromis assume : le temps est approximatif (1 cycle par instruction, +1 pour un chargement, +5 multiplication,
 * +35 division) et les interruptions sont prises aux frontieres de lots. L'etat architectural (registres, memoire)
 * est identique a celui du coeur precis : voir tests/test_fast_cpu.c.
 */

#define PSX_FAST_BATCH_CYCLES 64u
/* Cycles ajoutes par une lecture memoire. La RAM de la PS1 est lente (5 a 7 cycles) : avec un cout trop faible, Crash Bandicoot 2 prend de
 * l'avance sur le lecteur de CD et suit des pointeurs pas encore charges. */
#ifndef PSX_LOAD_CYCLES
#define PSX_LOAD_CYCLES 4u
#endif

/* Execute environ `cycles` cycles. Retourne false en cas d'erreur fatale. */
bool psx_fast_run(PsxMachine *machine, uint32_t cycles);

/* Variante pour les tests : s'arrete aussi apres `max_instructions` instructions executees (fast ou lentes). */
bool psx_fast_run_ex(PsxMachine *machine, uint32_t cycles, uint32_t max_instructions,
                     uint32_t *instructions_done);

#endif
