#ifndef DREAMPSX_JIT_H
#define DREAMPSX_JIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dreampsx/machine.h"

/* Compilateur dynamique MIPS R3000A -> SH4 (Dreamcast).
 *
 * Le code PS1 courant (calcul, sauts, acces a la RAM) est traduit par blocs en code SH4 natif. Tout ce qui est rare
 * (COP0, GTE, multiplications, acces aux registres materiels, scratchpad, adresses non alignees, exceptions) reste
 * confie a l'interpreteur rapide puis au coeur precis : le bloc "abandonne" avant l'instruction concernee, qui est alors
 * executee par le chemin lent avec exactement sa semantique.
 *
 * Seulement sur SH4 : ailleurs, psx_jit_available() est faux et psx_jit_run() retombe sur psx_fast_run().
 */

bool psx_jit_available(void);

/* code_buffer : zone executable (alignee sur 4 octets), au moins 64 Kio. Appeler une fois avant psx_jit_run. */
bool psx_jit_init(PsxMachine *machine, void *code_buffer, size_t code_size);

/* Comme psx_fast_run. */
bool psx_jit_run(PsxMachine *machine, uint32_t cycles);

/* Pour les tests : s'arrete aussi apres au moins `max_instructions` instructions executees (par blocs entiers).
 * *instructions_done recoit le nombre exact d'instructions executees. */
bool psx_jit_run_ex(PsxMachine *machine, uint32_t cycles, uint32_t max_instructions, uint32_t *instructions_done);

typedef struct {
    uint32_t blocks_compiled, code_bytes, flushes, invalidations, block_runs, bails, fallback_steps, insns_in_blocks;
    uint32_t us_adv, us_step, us_compile, us_first, us_top, us_look, us_post, chop_steps; uint32_t mmio_fast; uint32_t links; uint32_t hle_runs; uint32_t hle_cycles; uint32_t idle_cycles; uint32_t evictions;   /* us_compile = rafraichissement des IRQ ; us_first = execution des blocs */   /* temps (us) : mise a jour des peripheriques, pas lents, compilation */
} PsxJitStats;
void psx_jit_get_stats(PsxJitStats *out);

#endif
