#include "dreampsx/gpu_hw.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

static int hw_sign_extend_11(uint32_t value)
{
    const unsigned bits = value & 0x7ffu;
    return (bits & 0x400u) != 0u ? (int)bits - 0x800 : (int)bits;
}

void psx_gpu_hw_init(PsxGpuHw *hw)
{
    if (!hw) return;
    memset(hw, 0, sizeof *hw);
    hw->enabled = true;
    hw->cur = -1;
    hw->display = -1;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) hw->list[i] = &hw->body[i];
    hw->spare = &hw->body[PSX_HW_LISTS];
    hw->shown = NULL;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Gestion des listes                                                                                              */

/* Avant de modifier la liste i : si c'est elle qui est affichee, lui donner un autre corps (keep : avec son contenu). */
static PsxHwList *hw_detach(PsxGpuHw *hw, unsigned i, bool keep)
{
    PsxHwList *const l = hw->list[i];
    PsxHwList *d;
    if (l != hw->shown) return l;
    d = hw->spare;
    memcpy(d, l, offsetof(PsxHwList, tex));
    if (keep) {
        memcpy(d->tex, l->tex, sizeof(PsxHwTexKey) * l->ntex);
        memcpy(d->box, l->box, sizeof(PsxHwTexBox) * l->ntex);
        memcpy(d->tri, l->tri, sizeof(PsxHwTri) * l->count);
    }
    hw->list[i] = d;
    hw->spare = NULL;
    return d;
}

static void hw_restart(PsxHwList *l)
{
    l->stale = false; l->count = 0u; l->ntex = 0u; l->overwritten = 0u; l->frame_start = 0u; l->area = 0.0f;
    memset(l->tex_hash, 0, sizeof l->tex_hash);
}

typedef struct { int l, t, r, b; } HwRect;

static int64_t hw_rect_area(const HwRect *a) { return a->r < a->l || a->b < a->t ? 0 : (int64_t)(a->r - a->l + 1) * (a->b - a->t + 1); }

static int64_t hw_overlap(const HwRect *a, const PsxHwList *l)
{
    const HwRect i = { a->l > l->left ? a->l : l->left, a->t > l->top ? a->t : l->top,
                       a->r < l->right ? a->r : l->right, a->b < l->bottom ? a->b : l->bottom };
    return hw_rect_area(&i);
}

static float hw_list_area(const PsxHwList *l) { return (float)(l->right - l->left + 1) * (float)(l->bottom - l->top + 1); }

static HwRect hw_display_rect(const PsxGpu *gpu)
{
    PsxGpuDisplayModeInfo mi;
    HwRect r;
    int w = 320, h = 240;
    if (psx_gpu_get_display_mode_info(gpu, &mi) && mi.width && mi.height) { w = (int)mi.width; h = (int)mi.height; }
    r.l = (int)gpu->display.start_x; r.t = (int)gpu->display.start_y;
    r.r = r.l + w - 1; r.b = r.t + h - 1;
    if (r.r > 1023) r.r = 1023;
    if (r.b > 511) r.b = 511;
    return r;
}

/* Liste a reutiliser pour un nouveau tampon : libre, sinon celle qui le recouvre, sinon la plus ancienne non affichee. */
static int hw_new_list(PsxGpuHw *hw, const HwRect *r)
{
    int best = -1;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        if (l->used && hw_overlap(r, l) != 0) l->used = false;      /* memoire reprise par un autre tampon */
        if (best < 0) best = (int)i;
        else if (hw->list[best]->used && (!l->used || l->stamp < hw->list[best]->stamp)) best = (int)i;
    }
    {
        PsxHwList *l = hw_detach(hw, (unsigned)best, false);
        hw_restart(l);
        l->used = true; l->dirty = false; l->confirmed = false; l->vram_bg = false; l->uploaded = false;
        l->left = r->l; l->top = r->t; l->right = r->r; l->bottom = r->b;
        l->stamp = ++hw->clock;
    }
    return best;
}

/* Tampon actuellement affiche. */
static int hw_display_list(const PsxGpu *gpu, const HwRect *d)
{
    const PsxGpuHw *hw = gpu->hw;
    const int64_t half = hw_rect_area(d) / 2;
    int64_t most = 0;
    int best = -1;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        const PsxHwList *l = hw->list[i];
        const int64_t o = l->used ? hw_overlap(d, l) : 0;
        if (o >= half && o > most) { most = o; best = (int)i; }
    }
    return best;
}

/* Quel tampon d'image vise la zone de dessin ? -1 : aucun (rendu dans une texture). */
static int hw_select(PsxGpu *gpu)
{
    PsxGpuHw *const hw = gpu->hw;
    HwRect a = { (int)gpu->draw_area_left, (int)gpu->draw_area_top, (int)gpu->draw_area_right, (int)gpu->draw_area_bottom };
    const HwRect d = hw_display_rect(gpu);
    const int64_t screen = hw_rect_area(&d), size = hw_rect_area(&a);
    const int ox = gpu->draw_offset_x, oy = gpu->draw_offset_y;
    int64_t most = 0;
    int best = -1;
    unsigned confirmed = 0u;
    if (size == 0) return -1;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        const PsxHwList *l = hw->list[i];
        int64_t o;
        if (!l->used) continue;
        if (l->confirmed) ++confirmed;
        o = hw_overlap(&a, l);
        if (o == 0) continue;
        /* une zone qui couvre plusieurs tampons : c'est le decalage de dessin qui choisit */
        if (ox >= l->left && ox <= l->right && oy >= l->top && oy <= l->bottom) o += screen * 4;
        if (o > most) { most = o; best = (int)i; }
    }
    if (size > screen * 3 / 2) {
        if (most >= screen * 4) return best;
        a.l = ox < 0 || ox > 1023 ? 0 : ox; a.t = oy < 0 || oy > 511 ? 0 : oy;
        a.r = a.l + (d.r - d.l); a.b = a.t + (d.b - d.t);
        if (a.r > 1023) a.r = 1023;
        if (a.b > 511) a.b = 511;
        return hw_new_list(hw, &a);
    }
    if (best >= 0 && (most >= screen * 4 ? most - screen * 4 : most) * 2 >= size) return best;
    if (confirmed >= 2u || size * 2 < screen) return -1;
    return hw_new_list(hw, &a);
}

/* Une nouvelle image commence dans la liste : on repart de zero, sauf si la precedente est petite (ecran fixe que le jeu
 * ne fait que completer) ; la publication decidera alors s'il faut la garder. */
#define HW_KEEP_MAX 600u
static PsxHwList *hw_writable(PsxGpuHw *hw, unsigned i)
{
    PsxHwList *l = hw->list[i];
    const bool keep = !l->stale || l->count <= HW_KEEP_MAX;
    if (l == hw->shown) l = hw_detach(hw, i, keep);
    if (l->stale) {
        if (!keep) hw_restart(l);
        l->stale = false; l->frame_start = l->count; l->area = 0.0f;
    }
    return l;
}

static PsxHwList *hw_current(PsxGpu *gpu) { return hw_writable(gpu->hw, (unsigned)gpu->hw->cur); }

bool psx_gpu_hw_capture(PsxGpu *gpu)
{
    PsxGpuHw *const hw = gpu->hw;
    if (!hw->cur_valid) { hw->cur = hw_select(gpu); hw->cur_valid = true; }
    if (hw->cur >= 0) return true;
    /* rendu dans une texture : le rasteriseur logiciel va changer ces pixels */
    psx_gpu_hw_texture_dirty(gpu, gpu->draw_area_left, gpu->draw_area_top, gpu->draw_area_right - gpu->draw_area_left + 1u,
                             gpu->draw_area_bottom - gpu->draw_area_top + 1u);
    return false;
}

void psx_gpu_hw_area_changed(PsxGpu *gpu)
{
    if (gpu && gpu->hw) gpu->hw->cur_valid = false;
}

void psx_gpu_hw_display_changed(PsxGpu *gpu)
{
    PsxGpuHw *hw;
    PsxHwList *l;
    HwRect d;
    int i;
    if (!gpu || !gpu->hw) return;
    hw = gpu->hw;
    d = hw_display_rect(gpu);
    hw->cur_valid = false;
    i = hw_display_list(gpu, &d);
    if (i < 0) i = hw_new_list(hw, &d);
    /* le tampon qui vient de quitter l'ecran sera redessine par le jeu */
    if (hw->display >= 0 && hw->display != i) hw->list[hw->display]->stale = true;
    hw->display = i;
    l = hw->list[i];
    l->confirmed = true;
    l->left = d.l; l->top = d.t; l->right = d.r; l->bottom = d.b;
    for (int k = 0; k < (int)PSX_HW_LISTS; ++k)              /* restes d'un ancien mode d'affichage */
        if (k != i && hw->list[k]->used && hw_overlap(&d, hw->list[k]) != 0) hw->list[k]->used = false;
}

const PsxHwList *psx_gpu_hw_shown(const PsxGpuHw *hw)
{
    return (hw && hw->shown_valid) ? hw->shown : NULL;
}

static void hw_publish(PsxGpuHw *hw, PsxHwList *l)
{
    if (hw->shown != l) {
        bool shared = hw->shown == NULL;
        for (unsigned i = 0; i < PSX_HW_LISTS; ++i) if (hw->list[i] == hw->shown) shared = true;
        if (!shared) hw->spare = hw->shown;         /* l'ancienne image n'etait plus dans la table : son corps se libere */
        hw->shown = l;
    }
    hw->shown_valid = true;
    hw->shown_serial++;
}

/* Fin d'une image dans une liste qui avait garde la precedente. */
static void hw_settle(PsxHwList *l)
{
    const unsigned first = l->frame_start, n = l->count - first;
    if (first == 0u || n == 0u) return;
    if (l->area >= hw_list_area(l) * 0.9f) {                       /* tout l'ecran a ete redessine */
        memmove(l->tri, l->tri + first, sizeof(PsxHwTri) * n);
        l->count = n;
    } else {                                                /* complement : retirer les anciens triangles redessines a l'identique */
        unsigned o = 0u;
        for (unsigned i = 0; i < l->count; ++i) {
            bool again = false;
            if (i < first && n <= HW_KEEP_MAX)
                for (unsigned k = first; k < l->count && !again; ++k) again = l->tri[k].n == l->tri[i].n && l->tri[k].tex == l->tri[i].tex && memcmp(l->tri[k].v, l->tri[i].v, sizeof l->tri[i].v[0] * l->tri[i].n) == 0;
            if (!again) { if (o != i) l->tri[o] = l->tri[i]; ++o; }
        }
        l->count = o;
    }
    l->frame_start = 0u;
}

void psx_gpu_hw_scanline(PsxGpu *gpu, bool vblank)
{
    PsxGpuHw *hw;
    PsxHwList *l;
    if (!gpu || !gpu->hw) return;
    hw = gpu->hw;
    if (!vblank || hw->prev_vblank) { hw->prev_vblank = vblank; return; }
    hw->prev_vblank = true;
    if (hw->display < 0) psx_gpu_hw_display_changed(gpu);
    l = hw->list[hw->display];
    if (l->count == 0u || (gpu->display.mode & 0x10u) != 0u) { hw->shown_valid = false; l->uploaded = false; return; }
    if (l->dirty || !hw->shown_valid) {
        l->disp_x = (int)gpu->display.start_x; l->disp_y = (int)gpu->display.start_y;
        if (l->dirty && !l->uploaded && l->area >= hw_list_area(l) * 0.9f) l->vram_bg = false;      /* tout est redessine : fond invisible */
        if (l->dirty) hw_settle(l);
        hw_publish(hw, l);
        l->dirty = false; l->uploaded = false;
        /* le jeu dessine dans le tampon affiche (tampon simple) : la prochaine image recommence */
        if (hw->cur == hw->display) l->stale = true;
    }
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Textures                                                                                                        */

_Static_assert(sizeof(PsxHwTexKey) == 12u, "PsxHwTexKey : 3 mots");
static inline bool hw_same_key(const PsxHwTexKey *a, const PsxHwTexKey *b)
{
    typedef uint32_t __attribute__((may_alias, aligned(2))) KeyWord;
    const KeyWord *const x = (const KeyWord *)(const void *)a, *const y = (const KeyWord *)(const void *)b;
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2];
}

static unsigned hw_tex_index(PsxHwList *l, const PsxHwTexKey *k)
{
    static unsigned last;                        /* la texture du triangle precedent, le plus souvent */
    unsigned h;
    if (last < l->ntex && hw_same_key(&l->tex[last], k)) return last + 1u;
    h = (k->clut * 0x9e5u + (k->page_x >> 6u) * 0x35u + (k->page_y >> 8u) * 0x211u + k->depth * 0x10fu + k->win_off_x * 7u + k->win_off_y * 0x4du) & (PSX_HW_TEX_HASH - 1u);
    while (l->tex_hash[h] != 0) {
        const unsigned i = (unsigned)l->tex_hash[h] - 1u;
        if (hw_same_key(&l->tex[i], k)) { last = i; return i + 1u; }
        h = (h + 1u) & (PSX_HW_TEX_HASH - 1u);
    }
    if (l->ntex >= PSX_HW_MAX_TEX) return 1u;   /* table pleine : approximation */
    l->tex_hash[h] = (int16_t)(l->ntex + 1u);
    l->tex[l->ntex] = *k;
    l->box[l->ntex] = (PsxHwTexBox){ 256u, 256u, 0u, 0u };
    last = l->ntex;
    return ++l->ntex;
}

static void hw_make_key(const PsxGpu *gpu, PsxHwTexKey *k, unsigned tpage, unsigned clut)
{
    memset(k, 0, sizeof *k);
    k->page_x = (uint16_t)((tpage & 0x0fu) * 64u);
    k->page_y = (uint16_t)(((tpage >> 4u) & 1u) * 256u);
    k->depth = (uint8_t)((tpage >> 7u) & 3u);
    k->clut = (uint16_t)(k->depth == 2u ? 0u : (clut & 0x7fffu));
    k->win_mask_x = (uint8_t)gpu->texture_window_mask_x;
    k->win_mask_y = (uint8_t)gpu->texture_window_mask_y;
    k->win_off_x = (uint8_t)gpu->texture_window_offset_x;
    k->win_off_y = (uint8_t)gpu->texture_window_offset_y;
}

void psx_gpu_hw_texture_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h)
{
    unsigned c0, c1, r0, r1;
    if (!gpu || !gpu->hw || w == 0u || h == 0u || x >= 1024u || y >= 512u) return;
    c0 = x / 64u; c1 = (x + w - 1u) / 64u; if (c1 > 15u) c1 = 15u;
    r0 = y / 32u; r1 = (y + h - 1u) / 32u; if (r1 > 15u) r1 = 15u;
    for (unsigned r = r0; r <= r1; ++r)
        for (unsigned c = c0; c <= c1; ++c) gpu->hw->tile_gen[r * 16u + c]++;
}

void psx_gpu_hw_vram_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h)
{
    psx_gpu_hw_texture_dirty(gpu, x, y, w, h);
    psx_gpu_hw_covered(gpu, x, y, w, h);
}

uint32_t psx_gpu_hw_tex_version(const PsxGpu *gpu, const PsxHwTexKey *key, unsigned u0, unsigned v0, unsigned w, unsigned h)
{
    const PsxGpuHw *hw = gpu->hw;
    const unsigned shift = 2u - (key->depth > 2u ? 2u : key->depth);        /* texels par mot : 4, 2, 1 */
    uint32_t ver = 0u;
    if (!hw) return 0u;
    if (key->win_mask_x) { u0 = 0u; w = 256u; }
    if (key->win_mask_y) { v0 = 0u; h = 256u; }
    for (unsigned r = (key->page_y + v0) / 32u; r <= (key->page_y + v0 + h - 1u) / 32u; ++r)
        for (unsigned c = (key->page_x + (u0 >> shift)) / 64u; c <= (key->page_x + ((u0 + w - 1u) >> shift)) / 64u; ++c)
            ver = ver * 31u + hw->tile_gen[(r & 15u) * 16u + (c & 15u)];
    if (key->depth != 2u) {
        const unsigned n = key->depth == 0u ? 16u : 256u;
        const unsigned cx = (key->clut & 0x3fu) * 16u, cy = (key->clut >> 6u) & 0x1ffu;
        for (unsigned i = 0; i < n; ++i) ver = ver * 33u + gpu->vram[cy * PSX_GPU_VRAM_WIDTH + ((cx + i) & 1023u)];
    }
    return ver;
}

/* Couleur PS1 (BGR555) vers ARGB1555 ; 0 = transparent. */
static inline uint16_t hw_argb(uint32_t c)
{
    return c == 0u ? 0u : (uint16_t)(0x8000u | ((c & 0x1fu) << 10u) | (c & 0x03e0u) | ((c >> 10u) & 0x1fu));
}

void psx_gpu_hw_decode_texture(const PsxGpu *gpu, const PsxHwTexKey *key, unsigned u0, unsigned v0, unsigned w, unsigned h,
                               uint16_t *out, bool *has_alpha, bool *has_semi)
{
    uint16_t clut[256];
    uint32_t all = 0x8000u, semi = 0u;
    const unsigned shift = 2u - (key->depth > 2u ? 2u : key->depth);
    const unsigned wmx = (key->win_mask_x & 0x1fu) << 3u, wmy = (key->win_mask_y & 0x1fu) << 3u;
    const unsigned wox = ((unsigned)key->win_off_x & key->win_mask_x & 0x1fu) << 3u;
    const unsigned woy = ((unsigned)key->win_off_y & key->win_mask_y & 0x1fu) << 3u;

    if (key->depth != 2u) {
        const unsigned n = key->depth == 0u ? 16u : 256u;
        const unsigned cx = (key->clut & 0x3fu) * 16u, cy = (key->clut >> 6u) & 0x1ffu;
        for (unsigned i = 0; i < n; ++i) {
            const uint32_t c = gpu->vram[cy * PSX_GPU_VRAM_WIDTH + ((cx + i) & 1023u)];
            semi |= c; clut[i] = hw_argb(c);
        }
    }
    for (unsigned v = v0; v < v0 + h; ++v, out += w) {
        const uint16_t *row = &gpu->vram[((key->page_y + ((v & 255u & ~wmy) | woy)) & 511u) * PSX_GPU_VRAM_WIDTH];
        if (wmx == 0u && key->page_x + ((u0 + w) >> shift) <= 1024u) {
            /* cas courant (pas de fenetre horizontale) : un mot de la VRAM a la fois */
            const uint16_t *p = row + key->page_x + (u0 >> shift);
            uint16_t *o = out;
            if (key->depth == 0u) {
                for (unsigned n = w / 4u; n != 0u; --n, o += 4) {
                    const uint32_t x = *p++;
                    const uint16_t a = clut[x & 15u], b = clut[(x >> 4u) & 15u], c = clut[(x >> 8u) & 15u], d = clut[x >> 12u];
                    o[0] = a; o[1] = b; o[2] = c; o[3] = d; all &= a & b & c & d;
                }
            } else if (key->depth == 1u) {
                for (unsigned n = w / 2u; n != 0u; --n, o += 2) {
                    const uint32_t x = *p++;
                    const uint16_t a = clut[x & 255u], b = clut[x >> 8u];
                    o[0] = a; o[1] = b; all &= a & b;
                }
            } else {
                for (unsigned n = w; n != 0u; --n) { const uint32_t x = *p++; const uint16_t a = hw_argb(x); semi |= x; *o++ = a; all &= a; }
            }
            continue;
        }
        for (unsigned i = 0; i < w; ++i) {
            const unsigned u = ((u0 + i) & 255u & ~wmx) | wox;
            const uint32_t x = row[(key->page_x + (u >> shift)) & 1023u];
            uint16_t c;
            if (key->depth == 0u) c = clut[(x >> ((u & 3u) * 4u)) & 15u];
            else if (key->depth == 1u) c = clut[(x >> ((u & 1u) * 8u)) & 255u];
            else { c = hw_argb(x); semi |= x; }
            out[i] = c; all &= c;
        }
    }
    if (has_alpha) *has_alpha = all == 0u;
    if (has_semi) *has_semi = (semi & 0x8000u) != 0u;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Decoupage et emission                                                                                           */

#define HW_MAXV 8

/* 5 mots : bien moins cher en ligne que l'appel a memcpy genere pour une affectation de structure */
typedef uint32_t __attribute__((may_alias)) HwWord;
_Static_assert(sizeof(PsxHwVertex) == 20u, "PsxHwVertex : 5 mots");
static inline void hw_vcopy(PsxHwVertex *d, const PsxHwVertex *s)
{
    HwWord *const o = (HwWord *)(void *)d;
    const HwWord *const i = (const HwWord *)(const void *)s;
    const uint32_t a = i[0], b = i[1], c = i[2], e = i[3], f = i[4];
    o[0] = a; o[1] = b; o[2] = c; o[3] = e; o[4] = f;
}

static int hw_clip_edge(const PsxHwVertex *in, int n, PsxHwVertex *out, int axis, float bound, int keep_greater)
{
    int m = 0;
    for (int i = 0; i < n; ++i) {
        const PsxHwVertex *a = &in[i], *b = &in[i + 1 < n ? i + 1 : 0];
        const float av = axis ? a->y : a->x, bv = axis ? b->y : b->x;
        const bool ain = keep_greater ? av >= bound : av <= bound;
        const bool bin = keep_greater ? bv >= bound : bv <= bound;
        if (ain && m < HW_MAXV) hw_vcopy(&out[m++], a);
        if (ain != bin && m < HW_MAXV) {
            const float t = (bound - av) / (bv - av);
            PsxHwVertex c;
            c.x = a->x + (b->x - a->x) * t; c.y = a->y + (b->y - a->y) * t;
            c.u = a->u + (b->u - a->u) * t; c.v = a->v + (b->v - a->v) * t;
            c.r = (uint8_t)(a->r + ((int)b->r - (int)a->r) * t + 0.5f);
            c.g = (uint8_t)(a->g + ((int)b->g - (int)a->g) * t + 0.5f);
            c.b = (uint8_t)(a->b + ((int)b->b - (int)a->b) * t + 0.5f);
            out[m++] = c;
        }
    }
    return m;
}

static PsxHwTri *hw_new_prim(PsxGpu *gpu, PsxHwList *l)
{
    if (l->count >= PSX_HW_MAX_TRIS) {
        /* liste pleine : on oublie la moitie la plus ancienne (en grande partie recouverte par la suite) */
        const unsigned keep = PSX_HW_MAX_TRIS / 2u;
        memmove(l->tri, l->tri + (l->count - keep), sizeof(PsxHwTri) * keep);
        l->count = keep; l->frame_start = 0u;
        gpu->hw->dropped++;
    }
    l->stamp = ++gpu->hw->clock;
    l->dirty = true; l->overwritten = 0u;
    return &l->tri[l->count++];
}

/* Polygone convexe donne en eventail. */
static void hw_push(PsxGpu *gpu, PsxHwList *l, const PsxHwVertex *src, int n, unsigned tex, unsigned blend, const HwRect *area)
{
    bool clip = area != NULL;
    PsxHwVertex a[HW_MAXV], b[HW_MAXV];
    const PsxHwVertex *o = src;
    int cnt = n;
    if (clip) {
        /* cas courant : tout est deja dans la zone de dessin */
        bool inside = true;
        for (int i = 0; i < n && inside; ++i)
            inside = src[i].x >= (float)area->l && src[i].x <= (float)(area->r + 1) && src[i].y >= (float)area->t && src[i].y <= (float)(area->b + 1);
        clip = !inside;
    }
    if (clip) {
        cnt = hw_clip_edge(src, cnt, b, 0, (float)area->l, 1);   if (cnt < 3) return;
        cnt = hw_clip_edge(b, cnt, a, 0, (float)(area->r + 1), 0); if (cnt < 3) return;
        cnt = hw_clip_edge(a, cnt, b, 1, (float)area->t, 1);    if (cnt < 3) return;
        cnt = hw_clip_edge(b, cnt, a, 1, (float)(area->b + 1), 0); if (cnt < 3) return;
        o = a;
    }
    for (int i = 1; i + 1 < cnt; i += 2) {
        PsxHwTri *const t = hw_new_prim(gpu, l);
        const bool quad = i + 2 < cnt;
        hw_vcopy(&t->v[0], &o[0]); hw_vcopy(&t->v[1], &o[i]);
        if (quad) { hw_vcopy(&t->v[2], &o[i + 2]); hw_vcopy(&t->v[3], &o[i + 1]); } else hw_vcopy(&t->v[2], &o[i + 1]);
        t->tex = (uint16_t)tex; t->blend = (uint8_t)blend; t->n = quad ? 4u : 3u;
        if (!blend) for (int k = i; k <= i + (quad ? 1 : 0); ++k)
            l->area += 0.5f * fabsf((o[k].x - o[0].x) * (o[k + 1].y - o[0].y) - (o[k + 1].x - o[0].x) * (o[k].y - o[0].y));
    }
}

/* Agrandit la partie utile d'une texture. Au-dela de 256, la page se repete : on la prend entiere. */
static void hw_use_tex(PsxHwList *l, unsigned tex, unsigned u0, unsigned v0, unsigned u1, unsigned v1)
{
    PsxHwTexBox *b = &l->box[tex - 1u];
    if (u1 > 256u) { u0 = 0u; u1 = 256u; }
    if (v1 > 256u) { v0 = 0u; v1 = 256u; }
    if (u0 < b->u0) b->u0 = (uint16_t)u0;
    if (v0 < b->v0) b->v0 = (uint16_t)v0;
    if (u1 > b->u1) b->u1 = (uint16_t)u1;
    if (v1 > b->v1) b->v1 = (uint16_t)v1;
}

/* Zone de dessin active, limitee au tampon de la liste. */
static HwRect hw_clip_area(const PsxGpu *gpu, const PsxHwList *l)
{
    HwRect r = { (int)gpu->draw_area_left, (int)gpu->draw_area_top, (int)gpu->draw_area_right, (int)gpu->draw_area_bottom };
    if (r.l < l->left) r.l = l->left;
    if (r.t < l->top) r.t = l->top;
    if (r.r > l->right) r.r = l->right;
    if (r.b > l->bottom) r.b = l->bottom;
    return r;
}

static bool hw_too_big(const PsxHwVertex *v)
{
    const float d0 = v[0].x - v[1].x, d1 = v[1].x - v[2].x, d2 = v[2].x - v[0].x;
    const float e0 = v[0].y - v[1].y, e1 = v[1].y - v[2].y, e2 = v[2].y - v[0].y;
    if (fabsf(d0) > 1023.0f || fabsf(d1) > 1023.0f || fabsf(d2) > 1023.0f) return true;
    if (fabsf(e0) > 511.0f || fabsf(e1) > 511.0f || fabsf(e2) > 511.0f) return true;
    return false;
}

static void hw_quad(PsxGpu *gpu, PsxHwList *l, float x0, float y0, float x1, float y1, const PsxHwVertex *proto,
                    float u0, float v0, float u1, float v1, unsigned tex, unsigned blend, const HwRect *clip);

static void hw_vertex(PsxGpu *gpu, PsxHwVertex *v, uint32_t xy, uint32_t color)
{
    v->x = (float)(hw_sign_extend_11(xy) + gpu->draw_offset_x);
    v->y = (float)(hw_sign_extend_11(xy >> 16u) + gpu->draw_offset_y);
    v->u = v->v = 0.0f;
    v->r = (uint8_t)(color & 0xffu); v->g = (uint8_t)((color >> 8u) & 0xffu); v->b = (uint8_t)((color >> 16u) & 0xffu);
}

/* Les coordonnees PS1 designent le coin d'un texel : l'arrondi du moteur 3D peut tomber juste avant, sur le voisin. Une forme d'une seule couleur
 * (un seul texel, comme la peau dans Tomb Raider) vise le centre ; les autres sont decalees d'un rien. */
#define HW_TEXEL_BIAS(low, high) ((low) == (high) ? 0.5f : 0.03125f)

bool psx_gpu_hw_poly(PsxGpu *gpu, const uint32_t *w)
{
    const uint32_t first = w[0], op = first >> 24u;
    const bool gouraud = (op & 0x10u) != 0u, textured = (op & 4u) != 0u, raw = textured && (op & 1u) != 0u;
    const unsigned n = (op & 8u) ? 4u : 3u;
    uint32_t c[4], uv[4];
    int x[4], y[4], x0, x1, y0, y1;
    unsigned tex = 0u, blend = 0u;
    float du = 0.0f, dv = 0.0f;
    PsxHwList *l;
    HwRect area;
    c[0] = first; uv[0] = uv[1] = 0u;
    ++w;
    for (unsigned i = 0u; i < n; ++i) {
        if (i) c[i] = gouraud ? *w++ : first;
        x[i] = hw_sign_extend_11(*w) + gpu->draw_offset_x;
        y[i] = hw_sign_extend_11(*w++ >> 16u) + gpu->draw_offset_y;
        if (textured) uv[i] = *w++;
    }
    x0 = x1 = x[0]; y0 = y1 = y[0];
    for (unsigned i = 1u; i < n; ++i) {
        if (x[i] < x0) x0 = x[i]; else if (x[i] > x1) x1 = x[i];
        if (y[i] < y0) y0 = y[i]; else if (y[i] > y1) y1 = y[i];
    }
    if (x1 - x0 > 1023 || y1 - y0 > 511) return false;              /* la PS1 refuse les trop grands triangles, un par un */
    if (textured) {
        const uint32_t tpage = uv[1] >> 16u;
        if (((tpage >> 7u) & 3u) == 3u) return false;
        gpu->draw_mode = (gpu->draw_mode & ~0x1ffu) | (tpage & 0x1ffu);      /* reste en place pour les formes suivantes */
    }
    l = hw_current(gpu);
    area = hw_clip_area(gpu, l);
    if (x1 < area.l || x0 > area.r || y1 < area.t || y0 > area.b) return true;
    if (op & 2u) blend = ((gpu->draw_mode >> 5u) & 3u) + 1u;
    if (textured) {
        PsxHwTexKey key;
        unsigned u0 = uv[0] & 255u, u1 = u0, v0 = (uv[0] >> 8u) & 255u, v1 = v0;
        for (unsigned i = 1u; i < n; ++i) {
            const unsigned u = uv[i] & 255u, v = (uv[i] >> 8u) & 255u;
            if (u < u0) u0 = u; else if (u > u1) u1 = u;
            if (v < v0) v0 = v; else if (v > v1) v1 = v;
        }
        hw_make_key(gpu, &key, uv[1] >> 16u, uv[0] >> 16u);
        tex = hw_tex_index(l, &key);
        hw_use_tex(l, tex, u0, v0, u1 + 1u, v1 + 1u);
        du = HW_TEXEL_BIAS(u0, u1); dv = HW_TEXEL_BIAS(v0, v1);
    }
    {
        /* le PowerVR coupe lui-meme ce qui depasse de l'ecran : on ne decoupe que contre un bord interieur (bandes noires, fenetres) */
        const bool cut = (x0 < area.l && area.l > l->left) || (x1 > area.r + 1 && area.r < l->right) || (y0 < area.t && area.t > l->top) ||
                         (y1 > area.b + 1 && area.b < l->bottom);
        PsxHwVertex tmp[4], *v = tmp;
        PsxHwTri *t = NULL;
        if (!cut) { t = hw_new_prim(gpu, l); v = t->v; t->tex = (uint16_t)tex; t->blend = (uint8_t)blend; t->n = (uint8_t)n; }
        for (unsigned i = 0u; i < n; ++i) {
            const uint32_t color = raw ? 0x808080u : c[i];
            v[i].x = (float)x[i]; v[i].y = (float)y[i];
            if (textured) { v[i].u = (float)(uv[i] & 255u) + du; v[i].v = (float)((uv[i] >> 8u) & 255u) + dv; } else v[i].u = v[i].v = 0.0f;
            v[i].r = (uint8_t)color; v[i].g = (uint8_t)(color >> 8u); v[i].b = (uint8_t)(color >> 16u);
        }
        if (cut) {
            hw_push(gpu, l, tmp, 3, tex, blend, &area);
            if (n == 4u) hw_push(gpu, l, tmp + 1, 3, tex, blend, &area);
        } else if (!blend) {
            /* surface visible, au plus celle du rectangle qui l'entoure */
            int s = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]), box;
            if (s < 0) s = -s;
            if (n == 4u) { const int q = (x[2] - x[1]) * (y[3] - y[1]) - (x[3] - x[1]) * (y[2] - y[1]); s += q < 0 ? -q : q; }
            if (x0 < area.l) x0 = area.l;
            if (y0 < area.t) y0 = area.t;
            if (x1 > area.r) x1 = area.r;
            if (y1 > area.b) y1 = area.b;
            box = (x1 - x0) * (y1 - y0) * 2;
            l->area += (float)(s < box ? s : box) * 0.5f;
        }
    }
    return true;
}

void psx_gpu_hw_flat_tri(PsxGpu *gpu)
{
    PsxHwVertex v[3];
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    for (int i = 0; i < 3; ++i) hw_vertex(gpu, &v[i], gpu->parameters[i], gpu->command);
    if (hw_too_big(v)) return;
    hw_push(gpu, l, v, 3, 0u, (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, &area);
}

void psx_gpu_hw_gouraud_tri(PsxGpu *gpu)
{
    PsxHwVertex v[3];
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    hw_vertex(gpu, &v[0], gpu->parameters[0], gpu->command);
    hw_vertex(gpu, &v[1], gpu->parameters[2], gpu->parameters[1]);
    hw_vertex(gpu, &v[2], gpu->parameters[4], gpu->parameters[3]);
    if (hw_too_big(v)) return;
    hw_push(gpu, l, v, 3, 0u, (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, &area);
}

void psx_gpu_hw_textured_tri(PsxGpu *gpu, bool modulate, bool semi, bool gouraud)
{
    PsxHwVertex v[3];
    PsxHwTexKey key;
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    const uint32_t xy0 = gpu->parameters[0], uv0 = gpu->parameters[1];
    const uint32_t xy1 = gpu->parameters[gouraud ? 3u : 2u], uv1 = gpu->parameters[gouraud ? 4u : 3u];
    const uint32_t xy2 = gpu->parameters[gouraud ? 6u : 4u], uv2 = gpu->parameters[gouraud ? 7u : 5u];
    const uint32_t c1 = gouraud ? gpu->parameters[2] : gpu->command;
    const uint32_t c2 = gouraud ? gpu->parameters[5] : gpu->command;
    const unsigned tpage = uv1 >> 16u;
    unsigned tex;
    const uint32_t raw = 0x808080u;

    if (((tpage >> 7u) & 3u) == 3u) return;
    hw_vertex(gpu, &v[0], xy0, modulate ? gpu->command : raw);
    hw_vertex(gpu, &v[1], xy1, modulate ? c1 : raw);
    hw_vertex(gpu, &v[2], xy2, modulate ? c2 : raw);
    v[0].u = (float)(uv0 & 0xffu); v[0].v = (float)((uv0 >> 8u) & 0xffu);
    v[1].u = (float)(uv1 & 0xffu); v[1].v = (float)((uv1 >> 8u) & 0xffu);
    v[2].u = (float)(uv2 & 0xffu); v[2].v = (float)((uv2 >> 8u) & 0xffu);
    if (hw_too_big(v)) return;
    hw_make_key(gpu, &key, tpage, uv0 >> 16u);
    {
        const unsigned a = uv0 & 255u, b = uv1 & 255u, c = uv2 & 255u, d = (uv0 >> 8u) & 255u, e = (uv1 >> 8u) & 255u, f = (uv2 >> 8u) & 255u;
        const unsigned lu = a < b ? a : b, hu = a > b ? a : b, lv = d < e ? d : e, hv = d > e ? d : e;
        tex = hw_tex_index(l, &key);
        hw_use_tex(l, tex, lu < c ? lu : c, lv < f ? lv : f, (hu > c ? hu : c) + 1u, (hv > f ? hv : f) + 1u);
        for (int i = 0; i < 3; ++i) { v[i].u += a == b && b == c ? 0.5f : 0.03125f; v[i].v += d == e && e == f ? 0.5f : 0.03125f; }
    }
    hw_push(gpu, l, v, 3, tex, semi ? ((tpage >> 5u) & 3u) + 1u : 0u, &area);
}

static void hw_quad(PsxGpu *gpu, PsxHwList *l, float x0, float y0, float x1, float y1, const PsxHwVertex *proto,
                    float u0, float v0, float u1, float v1, unsigned tex, unsigned blend, const HwRect *clip)
{
    PsxHwVertex q[4];
    for (int i = 0; i < 4; ++i) q[i] = *proto;
    q[0].x = x0; q[0].y = y0; q[0].u = u0; q[0].v = v0;
    q[1].x = x1; q[1].y = y0; q[1].u = u1; q[1].v = v0;
    q[2].x = x1; q[2].y = y1; q[2].u = u1; q[2].v = v1;
    q[3].x = x0; q[3].y = y1; q[3].u = u0; q[3].v = v1;
    hw_push(gpu, l, q, 4, tex, blend, clip);
}

void psx_gpu_hw_rect(PsxGpu *gpu, unsigned width, unsigned height)
{
    PsxHwVertex p;
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    const uint32_t xy = gpu->parameters[0];
    if (width == 0u || height == 0u) return;
    hw_vertex(gpu, &p, xy, gpu->command);
    hw_quad(gpu, l, p.x, p.y, p.x + (float)width, p.y + (float)height, &p, 0, 0, 0, 0, 0u,
            (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, &area);
}

void psx_gpu_hw_textured_rect(PsxGpu *gpu, unsigned width, unsigned height, bool modulate, bool semi)
{
    PsxHwVertex p;
    PsxHwTexKey key;
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    const uint32_t xy = gpu->parameters[0], uv = gpu->parameters[1];
    const unsigned tpage = gpu->draw_mode & 0x1fffu;
    unsigned tex;
    const float bu = (float)(uv & 0xffu), bv = (float)((uv >> 8u) & 0xffu);
    if (width == 0u || height == 0u || ((gpu->draw_mode >> 7u) & 3u) == 3u) return;
    hw_vertex(gpu, &p, xy, modulate ? gpu->command : 0x808080u);
    hw_make_key(gpu, &key, tpage, uv >> 16u);
    tex = hw_tex_index(l, &key);
    hw_use_tex(l, tex, uv & 0xffu, (uv >> 8u) & 0xffu, (uv & 0xffu) + width, ((uv >> 8u) & 0xffu) + height);
    hw_quad(gpu, l, p.x, p.y, p.x + (float)width, p.y + (float)height, &p, bu, bv, bu + (float)width, bv + (float)height, tex,
            semi ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, &area);
}

/* Une image envoyee ou copiee dans un tampon d'image. Grande, ou avant tout dessin : elle devient le fond. Petite et par-dessus
 * une scene : un rectangle texture par la VRAM elle-meme. Une video arrive par bandes : on additionne. */
void psx_gpu_hw_covered(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h)
{
    PsxGpuHw *hw;
    HwRect r = { (int)x, (int)y, (int)(x + w) - 1, (int)(y + h) - 1 };
    if (!gpu || !gpu->hw || w == 0u || h == 0u || x >= 1024u || y >= 512u) return;
    hw = gpu->hw;
    if (r.r > 1023) r.r = 1023;
    if (r.b > 511) r.b = 511;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        const int64_t o = l->used ? hw_overlap(&r, l) : 0;
        uint32_t sum;
        if (o == 0) continue;
        sum = l->overwritten + (uint32_t)o;
        if (l->count == 0u || (float)sum >= hw_list_area(l) * 0.8f) {
            if (l->count != 0u) { l = hw_detach(hw, i, false); hw_restart(l); }
            l->vram_bg = true; l->uploaded = true; l->overwritten = 0u;
            continue;
        }
        if (w <= 2u) continue;                  /* simple nettoyage du bord (Tekken 3, a chaque image) : invisible, et cher a dessiner */
        l = hw_writable(hw, i);
        {
            const HwRect c = { l->left, l->top, l->right, l->bottom };
            const PsxHwVertex p = { 0, 0, 0, 0, 0x80u, 0x80u, 0x80u };
            for (int y0 = r.t; y0 <= r.b; y0 = (y0 | 255) + 1) {
                const int y1 = (y0 | 255) < r.b ? (y0 | 255) : r.b;
                for (int x0 = r.l; x0 <= r.r; ) {
                    const int page = x0 & ~63, x1 = page + 255 < r.r ? page + 255 : r.r;
                    PsxHwTexKey k;
                    unsigned tex;
                    memset(&k, 0, sizeof k);
                    k.page_x = (uint16_t)page; k.page_y = (uint16_t)(y0 & ~255); k.depth = 2u;
                    tex = hw_tex_index(l, &k);
                    hw_use_tex(l, tex, (unsigned)(x0 - page), (unsigned)(y0 & 255), (unsigned)(x1 + 1 - page), (unsigned)(y1 & 255) + 1u);
                    hw_quad(gpu, l, (float)x0, (float)y0, (float)(x1 + 1), (float)(y1 + 1), &p, (float)(x0 - page), (float)(y0 & 255),
                            (float)(x1 + 1 - page), (float)((y0 & 255) + y1 + 1 - y0), tex, 0u, &c);
                    x0 = x1 + 1;
                }
            }
        }
        l->overwritten = sum;
    }
}

/* Segment de droite : un ruban d'un pixel de large. */
void psx_gpu_hw_line(PsxGpu *gpu, uint32_t xy0, uint32_t c0, uint32_t xy1, uint32_t c1)
{
    PsxHwVertex a, b, q[4];
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    hw_vertex(gpu, &a, xy0, c0);
    hw_vertex(gpu, &b, xy1, c1);
    if (fabsf(a.x - b.x) > 1023.0f || fabsf(a.y - b.y) > 511.0f) return;
    if (fabsf(a.x - b.x) >= fabsf(a.y - b.y)) {
        if (a.x > b.x) { const PsxHwVertex t = a; a = b; b = t; }
        b.x += 1.0f;
        q[0] = a; q[1] = b; q[2] = b; q[3] = a; q[2].y += 1.0f; q[3].y += 1.0f;
    } else {
        if (a.y > b.y) { const PsxHwVertex t = a; a = b; b = t; }
        b.y += 1.0f;
        q[0] = a; q[1] = b; q[2] = b; q[3] = a; q[2].x += 1.0f; q[3].x += 1.0f;
    }
    hw_push(gpu, l, q, 4, 0u, (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, &area);
}

void psx_gpu_hw_fill(PsxGpu *gpu, uint32_t command, uint32_t xy, uint32_t wh)
{
    PsxGpuHw *hw = gpu->hw;
    const unsigned x = (xy & 0x3ffu) & ~15u, y = (xy >> 16u) & 0x1ffu;
    const unsigned w = ((wh & 0x3ffu) + 15u) & ~15u, h = (wh >> 16u) & 0x1ffu;
    const HwRect r = { (int)x, (int)y, (int)(x + w) - 1, (int)(y + h) - 1 };
    PsxHwVertex p;
    if (w == 0u || h == 0u) return;
    psx_gpu_hw_texture_dirty(gpu, x, y, w, h);
    if (!hw->cur_valid) { hw->cur = hw_select(gpu); hw->cur_valid = true; }      /* premier effacement d'un nouveau tampon */
    memset(&p, 0, sizeof p);
    p.r = (uint8_t)(command & 0xffu); p.g = (uint8_t)((command >> 8u) & 0xffu); p.b = (uint8_t)((command >> 16u) & 0xffu);
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        const int64_t o = l->used ? hw_overlap(&r, l) : 0;
        if (o == 0) continue;
        if ((float)o >= hw_list_area(l) * 0.85f) { l = hw_detach(hw, i, false); hw_restart(l); l->vram_bg = false; }
        else l = hw_writable(hw, i);
        {
            const HwRect c = { l->left, l->top, l->right, l->bottom };
            hw_quad(gpu, l, (float)r.l, (float)r.t, (float)(r.r + 1), (float)(r.b + 1), &p, 0, 0, 0, 0, 0u, 0u, &c);
        }
    }
}
