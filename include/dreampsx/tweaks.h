#ifndef DREAMPSX_TWEAKS_H
#define DREAMPSX_TWEAKS_H
#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/disc_image.h"
#include "dreampsx/machine.h"

/* Reglages propres a certains jeux : de petites retouches du programme en memoire, reconnues par le numero du disque puis par la forme du code
 * (jamais par une adresse seule). Un jeu inconnu, ou une version differente, n'est pas touche. */
typedef struct {
    char id[12];                /* « SLUS-00402 », vide si le disque n'a pas de numero */
    uint32_t active;            /* bit n : la retouche n a ete appliquee au moins une fois */
    uint32_t at[4];             /* adresse trouvee de chaque retouche, 0 : pas encore */
    uint64_t next;              /* prochaine verification (cycles PS1) */
    uint32_t scan;              /* reprise de la recherche */
} PsxTweaks;

void psx_tweaks_init(PsxTweaks *tweaks, const PsxDiscImage *disc);
/* A appeler regulierement (a chaque pas) : ne fait presque rien, sauf une verification par seconde PS1. */
void psx_tweaks_run(PsxTweaks *tweaks, PsxMachine *machine);
const char *psx_tweaks_id_from_path(const char *boot_path, char id[12]);
#endif
