#ifndef DREAMPSX_GPU_HW_H
#define DREAMPSX_GPU_HW_H

/*
 * Rendu materiel : au lieu de rasteriser les primitives PS1 dans la VRAM logicielle, le GPU les capture sous forme de
 * triangles (deja decoupes sur la zone de dessin) dans une liste par tampon d'image. Un moteur de rendu (PowerVR sur
 * Dreamcast) dessine ensuite la liste. La VRAM logicielle reste a jour pour les transferts CPU et les copies (textures,
 * sequences video), mais n'est plus ecrite par les polygones.
 *
 * Une liste correspond a un tampon d'image du jeu : le rectangle affiche par la console, retrouve par recouvrement avec
 * la zone de dessin. Ce qui est dessine ailleurs (textures calculees par le jeu) reste rasterise dans la VRAM.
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

#define PSX_HW_MAX_TRIS  3584u      /* triangles ou quadrilateres */
#define PSX_HW_MAX_TEX   512u
#define PSX_HW_TEX_HASH  1024u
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

/* Partie de la page reellement utilisee par les triangles de la liste (u1, v1 exclus). */
typedef struct { uint16_t u0, v0, u1, v1; } PsxHwTexBox;

/* Triangle (n = 3) ou quadrilatere (n = 4) : une bande, triangles 0-1-2 et 1-2-3, comme sur PS1 et PowerVR. Peut depasser de l'ecran. */
typedef struct {
    PsxHwVertex v[4];
    uint16_t tex;                /* 0 = sans texture, sinon indice+1 dans la table de textures */
    uint8_t  blend;              /* 0 = opaque ; 1..4 = semi-transparent mode 0..3 */
    uint8_t  n;
} PsxHwTri;

#define PSX_HW_BODIES (PSX_HW_LISTS + 2u)    /* + l'image affichee et une image precedente */
#define PSX_HW_COLS 11u              /* grille de suivi : cases de 64x16 pixels de la VRAM, relatives au tampon */
#define PSX_HW_ROWS 32u

typedef struct PsxHwList {
    bool used;
    bool stale;                  /* le tampon n'est plus affiche : le prochain dessin commence une nouvelle image */
    bool skip;                   /* image sautee : ses primitives sont ignorees, l'ancienne reste affichee (voir allow_skip) */
    bool dirty;                  /* des primitives ont ete ajoutees depuis la derniere publication */
    bool confirmed;              /* ce tampon a deja ete affiche (sinon : devine d'apres la zone de dessin) */
    bool vram_bg;                /* une image envoyee en VRAM se trouve sous les triangles */
    bool uploaded;               /* ... envoyee depuis la derniere publication */
    int left, top, right, bottom;/* rectangle du tampon d'image dans la VRAM (bords inclus) */
    int disp_x, disp_y;          /* coin de l'ecran au moment de la publication (le jeu change souvent de tampon juste apres le VBlank) */
    uint32_t stamp;              /* date de la derniere utilisation */
    uint32_t overwritten;        /* pixels copies par-dessus la scene depuis son dernier polygone */
    struct PsxHwList *prev;      /* image precedente du meme tampon : ce que la nouvelle ne recouvre pas en sera repris a la publication */
    int zone_l, zone_t, zone_r, zone_b;   /* union des zones de dessin utilisees par le jeu */
    float cover[PSX_HW_ROWS][PSX_HW_COLS];/* surface opaque dessinee par case dans l'image en cours */
    uint32_t full[PSX_HW_ROWS];   /* cases remplies, une fois l'image publiee (restes compris) */
    uint32_t last_page, last_window;      /* derniere texture demandee, telle que le jeu l'ecrit : meme texture au triangle suivant le plus souvent */
    unsigned last_tex;
    unsigned count;
    unsigned ntex;
    int16_t tex_hash[PSX_HW_TEX_HASH];
    PsxHwTexKey tex[PSX_HW_MAX_TEX];
    PsxHwTexBox box[PSX_HW_MAX_TEX];
    bool frozen[PSX_HW_MAX_TEX]; /* utilisee seulement par des restes d'images precedentes : ne pas la relire dans la VRAM */
    PsxHwTri tri[PSX_HW_MAX_TRIS];
} PsxHwList;

typedef struct PsxGpuHw {
    bool enabled;
    PsxHwList body[PSX_HW_BODIES];
    PsxHwList *list[PSX_HW_LISTS];
    int cur;                     /* liste visee par la zone de dessin active, -1 : hors ecran (rendu logiciel) */
    int display;                 /* liste du tampon affiche, -1 : pas encore connue */
    int clip_l, clip_t, clip_r, clip_b;   /* zone de dessin limitee au tampon vise */
    bool cur_valid;              /* faux : la zone, le decalage ou l'affichage a change, a recalculer */
    uint32_t tile_gen[256];      /* compteurs de modification par bloc 64x32 de la VRAM */
    struct { uint32_t xy, wh, sum; uint16_t color; bool valid; } filled[4];   /* derniers effacements : a refaire dans la VRAM seulement si elle a change */
    unsigned filled_next;
    uint32_t clock;
    uint32_t dropped;            /* triangles perdus (liste pleine) */
    /* Saut d'image. Quand l'emulation est en retard et que le jeu dessine a chaque VBlank, une image sur deux n'aurait de toute facon pas le temps
     * d'etre montree : on ne la prepare pas. L'emulation elle-meme ne change pas. */
    bool allow_skip;             /* mis par le frontend */
    bool last_skipped;
    uint32_t vblanks, last_start, no_skip_before;
    bool prev_vblank;
    bool shown_valid;            /* 'shown' contient l'image complete a afficher par-dessus la VRAM */
    uint32_t shown_serial;       /* augmente a chaque nouvelle publication */
    PsxHwList *shown;            /* derniere image complete ; partagee avec list[] sans copie, jusqu'a ce que le jeu redessine dedans */
} PsxGpuHw;

void psx_gpu_hw_init(PsxGpuHw *hw);

/* Appels depuis le GPU (gpu.c) quand gpu->hw est actif. */
/* Prepare la liste visee ; faux si la zone de dessin est hors ecran : la primitive doit alors etre rasterisee en VRAM. */
bool psx_gpu_hw_capture(PsxGpu *gpu);
void psx_gpu_hw_line(PsxGpu *gpu, uint32_t xy0, uint32_t c0, uint32_t xy1, uint32_t c1);
/* Polygone complet (commandes 0x20 a 0x3f, tous les mots a la suite) ; faux : a traiter par le chemin general. */
bool psx_gpu_hw_poly(PsxGpu *gpu, const uint32_t *words);
void psx_gpu_hw_flat_tri(PsxGpu *gpu);
void psx_gpu_hw_gouraud_tri(PsxGpu *gpu);
void psx_gpu_hw_textured_tri(PsxGpu *gpu, bool modulate, bool semi, bool gouraud);
void psx_gpu_hw_rect(PsxGpu *gpu, unsigned width, unsigned height);
void psx_gpu_hw_textured_rect(PsxGpu *gpu, unsigned width, unsigned height, bool modulate, bool semi);
/* Rend vrai si la VRAM contient deja cette couleur dans tout le rectangle : rien a y ecrire. */
bool psx_gpu_hw_fill(PsxGpu *gpu, uint32_t command, uint32_t xy, uint32_t wh, uint16_t color);
void psx_gpu_hw_area_changed(PsxGpu *gpu);
void psx_gpu_hw_display_changed(PsxGpu *gpu);
void psx_gpu_hw_vram_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h);      /* les deux a la fois : */
void psx_gpu_hw_texture_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h);   /* des pixels ont change : textures a refaire */
void psx_gpu_hw_covered(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h);         /* une image arrive par-dessus la scene */

/* Decodage d'un morceau w x h (w multiple de 16, u0 aussi) d'une texture PS1 en ARGB1555 (PowerVR).
 * *has_alpha : des texels sont transparents ; *has_semi : des texels suivent la semi-transparence de la primitive
 * (sans eux, un triangle « semi-transparent » se dessine opaque).
 * psx_gpu_hw_tex_version change des que ce morceau (ou la CLUT) a ete modifie dans la VRAM. */
void psx_gpu_hw_decode_texture(const PsxGpu *gpu, const PsxHwTexKey *key, unsigned u0, unsigned v0, unsigned w, unsigned h,
                               uint16_t *out, bool *has_alpha, bool *has_semi);
uint32_t psx_gpu_hw_tex_version(const PsxGpu *gpu, const PsxHwTexKey *key, unsigned u0, unsigned v0, unsigned w, unsigned h);

/* Image complete a dessiner par-dessus l'affichage de la VRAM (NULL si aucune). Publiee au VBlank. */
const PsxHwList *psx_gpu_hw_shown(const PsxGpuHw *hw);
/* A appeler a chaque ligne de balayage avec le niveau VBlank : publie l'image au debut du VBlank. */
void psx_gpu_hw_scanline(PsxGpu *gpu, bool vblank);

#ifdef __cplusplus
}
#endif

#endif
