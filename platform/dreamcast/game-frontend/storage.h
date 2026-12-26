#ifndef DREAMPSX_STORAGE_H
#define DREAMPSX_STORAGE_H
/* Fichiers sur Dreamcast : recherche des jeux et du BIOS (disque, carte SD), lecture rapide, reglages gardes sur VMU. */
#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/game_image.h"

#define GAMES_MAX 256u

typedef struct {
    char path[PSX_GAME_PATH_MAX];
    char title[80];
    PsxGameFormat format;
    uint32_t size;
} GameEntry;

typedef struct {
    uint8_t version;
    uint8_t speed;          /* 0 = rien, 1 = vitesse, 2 = details */
    uint8_t sound;          /* 0 = coupe, 1 = automatique */
    uint8_t triggers;       /* 0 = L1/R1, 1 = L2/R2 */
    uint8_t stick;          /* stick analogique = croix directionnelle */
    char last[PSX_GAME_PATH_MAX];  /* dernier jeu lance */
} Settings;

extern GameEntry g_games[GAMES_MAX];
extern unsigned g_game_count;
extern Settings g_settings;
extern const PsxGameIo storage_io;

void storage_init(void);                     /* monte la carte SD si elle est la */
void storage_scan(void);                     /* remplit g_games */
bool storage_load_bios(uint8_t *bios);       /* 512 Kio */
bool storage_read_small(const char *path, char *text, unsigned size);   /* petit fichier texte, termine par 0 */
void settings_load(void);
bool settings_save(void);                    /* faux : pas de VMU ou plus de place */
#endif
