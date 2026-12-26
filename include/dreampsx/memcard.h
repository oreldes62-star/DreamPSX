#ifndef DREAMPSX_MEMCARD_H
#define DREAMPSX_MEMCARD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Contenu d'une carte memoire PS1 : 16 blocs de 8 Kio (le bloc 0 est le repertoire), en trames de 128 octets. */
#define PSX_MEMCARD_SIZE   131072u
#define PSX_MEMCARD_BLOCK  8192u
#define PSX_MEMCARD_FRAME  128u
#define PSX_MEMCARD_PACKED_MAX (24u + PSX_MEMCARD_SIZE + PSX_MEMCARD_SIZE / 8u + 1u)

void psx_memcard_format(uint8_t *card);                      /* carte vide, prete a l'emploi */
unsigned psx_memcard_used(const uint8_t *card);              /* blocs occupes par des sauvegardes (0 a 15) */
/* Empreinte du repertoire et des blocs occupes ; 0 si la carte est vide. Les trames d'essai que les jeux ecrivent pour tester la carte n'y comptent pas. */
uint32_t psx_memcard_signature(const uint8_t *card);
/* Copie compacte : le repertoire et les blocs occupes seulement, compresses. Rend la taille, 0 si « out » est trop petit. */
size_t psx_memcard_pack(const uint8_t *card, uint8_t *out, size_t cap);
/* Faux si les donnees sont abimees : la carte n'est alors pas modifiee. */
bool psx_memcard_unpack(const uint8_t *data, size_t size, uint8_t *card);
/* Premiere sauvegarde : titre en ASCII et icone 16x16 (indices 0-15, palette PS1). Faux s'il n'y en a pas. */
bool psx_memcard_first_save(const uint8_t *card, char title[33], uint8_t icon[256], uint16_t palette[16]);
#endif
