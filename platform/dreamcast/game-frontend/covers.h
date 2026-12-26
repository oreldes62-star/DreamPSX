#ifndef DREAMPSX_COVERS_H
#define DREAMPSX_COVERS_H
#include <stddef.h>
#include "storage.h"

#define COVER_SIZE 160u
void covers_add_memory(void *base, size_t size);     /* tampons libres pendant le menu, alignes sur 32 octets */
bool covers_open(void);                              /* a l'ouverture de la liste */
void covers_close(void);                             /* avant de lancer un jeu */
void covers_select(const GameEntry *e);              /* cherche et prepare l'image du jeu (quelques dixiemes de seconde) */
void covers_forget(void);
bool covers_draw(float x, float y);                  /* dans la liste transparente ; change l'en-tete de polygone en cours */
#endif
