#ifndef DREAMPSX_GAME_IMAGE_H
#define DREAMPSX_GAME_IMAGE_H
/*
 * Ouverture d'un jeu PS1 quel que soit son format : CUE (un ou plusieurs BIN), BIN seul, ISO, CHD.
 * Le resultat est toujours une image virtuelle continue plus une feuille CUE a un seul fichier, donc psx_disc_mount_cue_reader() suffit ensuite.
 * L'acces aux fichiers passe par des fonctions fournies par l'appelant (KallistiOS sur Dreamcast, stdio dans les tests).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dreampsx/disc_image.h"

#define PSX_GAME_PATH_MAX 256u
#define PSX_GAME_MAX_SEGMENTS (2u * PSX_DISC_MAX_TRACKS)

typedef struct {
    void *user;
    /* Ouvre un fichier en lecture : renvoie une poignee (NULL si absent) et sa taille. */
    void *(*open)(void *user, const char *path, uint32_t *size);
    bool (*read)(void *user, void *handle, uint32_t offset, void *destination, uint32_t length);
    void (*close)(void *user, void *handle);
} PsxGameIo;

typedef enum { PSX_GAME_UNKNOWN = 0, PSX_GAME_CUE, PSX_GAME_BIN, PSX_GAME_ISO, PSX_GAME_CHD } PsxGameFormat;

typedef struct {
    uint32_t start, count;       /* secteurs de l'image virtuelle */
    int16_t file;                /* fichier source, -1 = silence */
    bool swap;                   /* echantillons audio dans l'autre ordre d'octets (CHD) */
    bool cooked;                 /* la source n'a que 2048 octets par secteur (ISO) : l'en-tete est reconstruit a la lecture */
    uint32_t source;             /* premier secteur dans le fichier (ou trame du CHD) */
} PsxGameSegment;

typedef struct {
    PsxGameIo io;
    PsxGameFormat format;
    uint32_t size;               /* octets de l'image virtuelle */
    uint16_t sector_size;        /* de l'image virtuelle : toujours 2352 une fois ouverte */
    uint8_t *group;              /* secteurs ISO lus d'avance */
    uint32_t group_first;
    int group_file;
    unsigned segment_count, track_count;
    PsxGameSegment segment[PSX_GAME_MAX_SEGMENTS];
    char (*path)[PSX_GAME_PATH_MAX];  /* fichiers BIN (allocation unique) */
    unsigned file_count;
    int open_file;               /* un seul BIN ouvert a la fois : le CD de la Dreamcast limite le nombre de fichiers ouverts */
    void *handle;
    char *cue;                   /* feuille CUE reconstruite */
    size_t cue_size;
    struct PsxGameChd *chd;
    const char *error;           /* raison du dernier echec, a montrer au joueur (UTF-8) */
} PsxGameImage;

/* Format devine d'apres l'extension. */
PsxGameFormat psx_game_format(const char *path);

/* Sur un echec, image->error dit pourquoi et tout est deja libere. */
bool psx_game_image_open(PsxGameImage *image, const PsxGameIo *io, const char *path);
void psx_game_image_close(PsxGameImage *image);
/* Meme signature que PsxDiscReadAt ; context = PsxGameImage*. */
bool psx_game_image_read(void *context, size_t offset, void *destination, size_t length);

#endif
