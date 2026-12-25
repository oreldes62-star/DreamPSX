#ifndef DREAMPSX_GPU_HW_H
#define DREAMPSX_GPU_HW_H

/*
 * Rendu materiel : au lieu de rasteriser les primitives PS1 dans la VRAM logicielle, le GPU les capture sous forme de
 * triangles (deja decoupes sur la zone de dessin) dans une liste par tampon d'image. Un moteur de rendu (PowerVR sur
 * Dreamcast) dessine ensuite la liste. La VRAM logicielle reste a jour pour les transferts CPU et les copies (textures,
 * sequences video), mais n'est plus ecrite par les polygones.
 *
 * Ordre de dessin : l'indice du triangle dans la liste donne la profondeur (algorithme du peintre via le Z du moteur).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dreampsx/gpu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PSX_HW_MAX_TRIS  6144u
#define PSX_HW_MAX_TEX   128u
#define PSX_HW_LISTS     3u

typedef struct {
    float x, y;          /* coordonnees VRAM (apres decalage de dessin), pixels */
    float u, v;          /* texels, 0..256 (peuvent depasser : le moteur repete) */
    uint8_t r, g, b;     /* couleur de sommet PS1 (0x80 = neutre en modulation) */
} PsxHwVertex;

typedef struct {
    uint16_t page_x, page_y;     /* page de texture dans la VRAM (pixels) */
    uint16_t clut;               /* mot CLUT brut (x/16 | y<<6) */
    uint8_t  depth;              /* 0 = 4 bits, 1 = 8 bits, 2 = 15 bits */
    uint8_t  win_mask_x, win_mask_y, win_off_x, win_off_y;
} PsxHwTexKey;

typedef struct {
    PsxHwVertex v[3];
    uint16_t tex;                /* 0 = sans texture, sinon indice+1 dans la table de textures */
    uint8_t  blend;              /* 0 = opaque ; 1..4 = semi-transparent mode 0..3 */
} PsxHwTri;

typedef struct {
    bool used;
    uint32_t stamp;              /* date de la derniere primitive ajoutee */
    uint32_t overwritten;        /* pixels copies par-dessus la scene depuis son dernier polygone */
    bool stale;                  /* le tampon n'est plus affiche : la prochaine primitive repart de zero */
    bool dirty;                  /* des primitives ont ete ajoutees depuis la derniere publication */
    int key_x, key_y;            /* coin haut-gauche de la zone de dessin */
    int left, top, right, bottom;
    int disp_x, disp_y;          /* coin de l'ecran au moment de la publication (le jeu change souvent de tampon juste apres le VBlank) */
    unsigned count;
    unsigned ntex;
    PsxHwTexKey tex[PSX_HW_MAX_TEX];
    PsxHwTri tri[PSX_HW_MAX_TRIS];
} PsxHwList;

typedef struct PsxGpuHw {
    bool enabled;
    PsxHwList body[PSX_HW_LISTS + 1u];
    PsxHwList *list[PSX_HW_LISTS];
    PsxHwList *spare;            /* corps libre (NULL quand 'shown' n'est plus dans list[]) */
    int cur;                     /* liste courante (zone de dessin active), -1 si aucune */
    uint32_t page_gen[32];       /* compteurs de modification par page 64x256 de la VRAM */
    uint32_t clock;
    uint32_t dropped;            /* triangles perdus (liste pleine) */
    bool prev_vblank;
    bool shown_valid;            /* 'shown' contient l'image complete a afficher par-dessus la VRAM */
    uint32_t shown_serial;       /* augmente a chaque nouvelle publication */
    PsxHwList *shown;            /* derniere image complete ; partagee avec list[] sans copie, jusqu'a ce que le jeu redessine dedans */
} PsxGpuHw;

void psx_gpu_hw_init(PsxGpuHw *hw);

/* Appels depuis le GPU (gpu.c) quand gpu->hw est actif. */
void psx_gpu_hw_flat_tri(PsxGpu *gpu);
void psx_gpu_hw_gouraud_tri(PsxGpu *gpu);
void psx_gpu_hw_textured_tri(PsxGpu *gpu, bool modulate, bool semi, bool gouraud);
void psx_gpu_hw_rect(PsxGpu *gpu, unsigned width, unsigned height);
void psx_gpu_hw_textured_rect(PsxGpu *gpu, unsigned width, unsigned height, bool modulate, bool semi);
void psx_gpu_hw_fill(PsxGpu *gpu, uint32_t command, uint32_t xy, uint32_t wh);
void psx_gpu_hw_area_changed(PsxGpu *gpu);
void psx_gpu_hw_display_changed(PsxGpu *gpu, unsigned old_x, unsigned old_y);
void psx_gpu_hw_vram_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h);      /* les deux a la fois : */
void psx_gpu_hw_texture_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h);   /* des pixels ont change : textures a refaire */
void psx_gpu_hw_covered(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h);         /* une image arrive par-dessus la scene */

/* Decodage d'une texture PS1 en 256x256 ARGB1555 (PowerVR) ; *has_alpha vrai si des texels transparents existent.
 * psx_gpu_hw_tex_version change des que la texture (page ou CLUT) a ete modifiee dans la VRAM. */
void psx_gpu_hw_decode_texture(const PsxGpu *gpu, const PsxHwTexKey *key, uint16_t *out, bool *has_alpha);
uint32_t psx_gpu_hw_tex_version(const PsxGpu *gpu, const PsxHwTexKey *key);

/* Liste a afficher pour une zone d'affichage commencant en (x, y), ou NULL (retomber sur l'affichage logiciel). */
PsxHwList *psx_gpu_hw_find(PsxGpuHw *hw, int display_x, int display_y);
/* Image complete a dessiner par-dessus l'affichage de la VRAM (NULL si aucune). Publiee au VBlank. */
const PsxHwList *psx_gpu_hw_shown(const PsxGpuHw *hw);
/* A appeler a chaque ligne de balayage avec le niveau VBlank : publie l'image au debut du VBlank. */
void psx_gpu_hw_scanline(PsxGpu *gpu, bool vblank);

#ifdef __cplusplus
}
#endif

#endif
