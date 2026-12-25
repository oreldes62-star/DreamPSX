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
        memcpy(d->tri, l->tri, sizeof(PsxHwTri) * l->count);
    }
    hw->list[i] = d;
    hw->spare = NULL;
    return d;
}

static void hw_restart(PsxHwList *l) { l->stale = false; l->count = 0u; l->ntex = 0u; l->overwritten = 0u; }

static PsxHwList *hw_list_for(PsxGpuHw *hw, int key_x, int key_y, bool create, int disp_x, int disp_y, unsigned *index)
{
    int free_i = -1, stale_i = -1, other_i = -1;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        if (l->used && l->key_x == key_x && l->key_y == key_y) { *index = i; return l; }
        if (!l->used) { if (free_i < 0) free_i = (int)i; continue; }
        if (l->stale && stale_i < 0) stale_i = (int)i;
        if (!(l->key_x == disp_x && l->key_y == disp_y) && other_i < 0) other_i = (int)i;
    }
    if (!create) return NULL;
    if (free_i < 0) free_i = other_i >= 0 ? other_i : (stale_i >= 0 ? stale_i : 0);
    {
        PsxHwList *l = hw_detach(hw, (unsigned)free_i, false);
        *index = (unsigned)free_i;
        l->used = true; l->stale = false;
        l->key_x = key_x; l->key_y = key_y;
        l->count = 0u; l->ntex = 0u; l->overwritten = 0u;
        return l;
    }
}

static PsxHwList *hw_current(PsxGpu *gpu)
{
    PsxGpuHw *hw = gpu->hw;
    PsxHwList *l;
    unsigned i;
    l = hw->cur >= 0 ? hw->list[hw->cur] : NULL;                    /* presque toujours la meme que la derniere fois */
    if (l && l->used && l->key_x == (int)gpu->draw_area_left && l->key_y == (int)gpu->draw_area_top) i = (unsigned)hw->cur;
    else l = hw_list_for(hw, (int)gpu->draw_area_left, (int)gpu->draw_area_top, true,
                         (int)gpu->display.start_x, (int)gpu->display.start_y, &i);
    hw->cur = (int)i;
    if (l == hw->shown) l = hw_detach(hw, i, !l->stale);
    l->left = (int)gpu->draw_area_left; l->top = (int)gpu->draw_area_top;
    l->right = (int)gpu->draw_area_right; l->bottom = (int)gpu->draw_area_bottom;
    if (l->stale) hw_restart(l);
    return l;
}

void psx_gpu_hw_area_changed(PsxGpu *gpu)
{
    PsxHwList *l;
    unsigned i;
    if (!gpu || !gpu->hw) return;
    /* ne cree pas de liste (fenetres de dessin partielles) : redemarre seulement une liste perimee */
    l = hw_list_for(gpu->hw, (int)gpu->draw_area_left, (int)gpu->draw_area_top, false, 0, 0, &i);
    if (l && l->stale) hw_restart(hw_detach(gpu->hw, i, false));
}

void psx_gpu_hw_display_changed(PsxGpu *gpu, unsigned old_x, unsigned old_y)
{
    PsxGpuHw *hw;
    PsxHwList *l;
    unsigned i;
    if (!gpu || !gpu->hw) return;
    hw = gpu->hw;
    if (old_x == gpu->display.start_x && old_y == gpu->display.start_y) return;
    /* le tampon qui vient de quitter l'ecran sera redessine par le jeu */
    l = hw_list_for(hw, (int)old_x, (int)old_y, false, 0, 0, &i);
    if (l) l->stale = true;
}

PsxHwList *psx_gpu_hw_find(PsxGpuHw *hw, int display_x, int display_y)
{
    PsxHwList *best = NULL;
    if (!hw || !hw->enabled) return NULL;
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        if (!l->used || l->count == 0u) continue;
        if (display_x >= l->left && display_x <= l->right && display_y >= l->top && display_y <= l->bottom)
            if (!best || l->stamp > best->stamp) best = l;
    }
    return best;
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

void psx_gpu_hw_scanline(PsxGpu *gpu, bool vblank)
{
    PsxGpuHw *hw;
    PsxHwList *l;
    if (!gpu || !gpu->hw) return;
    hw = gpu->hw;
    if (!vblank || hw->prev_vblank) { hw->prev_vblank = vblank; return; }
    hw->prev_vblank = true;
    l = psx_gpu_hw_find(hw, (int)gpu->display.start_x, (int)gpu->display.start_y);
    if (!l) { hw->shown_valid = false; return; }
    if (l->dirty || !hw->shown_valid) {
        l->disp_x = (int)gpu->display.start_x; l->disp_y = (int)gpu->display.start_y;
        hw_publish(hw, l);
        l->dirty = false;
        /* le jeu dessine dans le tampon affiche (tampon simple) : la prochaine image repart de zero */
        if (hw->cur >= 0 && hw->list[hw->cur] == l) l->stale = true;
    } else if (l->overwritten >= (uint32_t)(l->right - l->left + 1) * (uint32_t)(l->bottom - l->top + 1) / 2u) {
        /* une image a ete copiee par-dessus (video, ecran fixe) sans nouveau polygone : montrer la VRAM. Sinon on garde la derniere
         * scene : un jeu qui met plus d'une image a calculer la suivante ne doit pas clignoter. */
        hw->shown_valid = false;
        l->count = 0u; l->ntex = 0u; l->overwritten = 0u;
    }
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Textures                                                                                                        */

static inline bool hw_same_key(const PsxHwTexKey *a, const PsxHwTexKey *b)
{
    return a->page_x == b->page_x && a->clut == b->clut && a->page_y == b->page_y && a->depth == b->depth && a->win_mask_x == b->win_mask_x &&
           a->win_mask_y == b->win_mask_y && a->win_off_x == b->win_off_x && a->win_off_y == b->win_off_y;
}

static unsigned hw_tex_index(PsxHwList *l, const PsxHwTexKey *k)
{
    static unsigned last;                        /* la texture du triangle precedent, le plus souvent */
    if (last < l->ntex && hw_same_key(&l->tex[last], k)) return last + 1u;
    for (unsigned i = 0; i < l->ntex; ++i)
        if (hw_same_key(&l->tex[i], k)) { last = i; return i + 1u; }
    if (l->ntex >= PSX_HW_MAX_TEX) return 1u;   /* table pleine : approximation */
    l->tex[l->ntex] = *k;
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
    r0 = y / 256u; r1 = (y + h - 1u) / 256u; if (r1 > 1u) r1 = 1u;
    for (unsigned r = r0; r <= r1; ++r)
        for (unsigned c = c0; c <= c1; ++c) gpu->hw->page_gen[r * 16u + c]++;
}

void psx_gpu_hw_covered(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h)
{
    if (!gpu || !gpu->hw || w == 0u || h == 0u || x >= 1024u || y >= 512u) return;
    /* une video arrive par bandes : on additionne les surfaces recues dans la zone de chaque scene */
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = gpu->hw->list[i];
        if (l->used && (int)x <= l->right && (int)(x + w) > l->left && (int)y <= l->bottom && (int)(y + h) > l->top) l->overwritten += w * h;
    }
}

void psx_gpu_hw_vram_dirty(PsxGpu *gpu, unsigned x, unsigned y, unsigned w, unsigned h)
{
    psx_gpu_hw_texture_dirty(gpu, x, y, w, h);
    psx_gpu_hw_covered(gpu, x, y, w, h);
}

uint32_t psx_gpu_hw_tex_version(const PsxGpu *gpu, const PsxHwTexKey *key)
{
    const PsxGpuHw *hw = gpu->hw;
    const unsigned cols = key->depth == 0u ? 1u : (key->depth == 1u ? 2u : 4u);
    const unsigned row = key->page_y / 256u, col = key->page_x / 64u;
    uint32_t ver = 0u;
    if (!hw) return 0u;
    for (unsigned i = 0; i < cols; ++i) ver = ver * 31u + hw->page_gen[row * 16u + ((col + i) & 15u)];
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

void psx_gpu_hw_decode_texture(const PsxGpu *gpu, const PsxHwTexKey *key, uint16_t *out, bool *has_alpha)
{
    uint16_t clut[256];
    bool alpha = false;
    const unsigned wmx = (key->win_mask_x & 0x1fu) << 3u, wmy = (key->win_mask_y & 0x1fu) << 3u;
    const unsigned wox = ((unsigned)key->win_off_x & key->win_mask_x & 0x1fu) << 3u;
    const unsigned woy = ((unsigned)key->win_off_y & key->win_mask_y & 0x1fu) << 3u;

    if (key->depth != 2u) {
        const unsigned n = key->depth == 0u ? 16u : 256u;
        const unsigned cx = (key->clut & 0x3fu) * 16u, cy = (key->clut >> 6u) & 0x1ffu;
        for (unsigned i = 0; i < n; ++i) clut[i] = gpu->vram[cy * PSX_GPU_VRAM_WIDTH + ((cx + i) & 1023u)];
    }
    if (key->depth != 2u) for (unsigned i = 0; i < (key->depth == 0u ? 16u : 256u); ++i) clut[i] = hw_argb(clut[i]);
    if (wmx == 0u && key->page_x + (key->depth == 0u ? 64u : key->depth == 1u ? 128u : 256u) <= 1024u) {
        /* cas courant (pas de fenetre horizontale) : un mot de la VRAM a la fois */
        uint32_t all = 0x8000u;
        for (unsigned v = 0; v < 256u; ++v) {
            const uint16_t *p = &gpu->vram[((key->page_y + ((v & ~wmy) | woy)) & 511u) * PSX_GPU_VRAM_WIDTH + key->page_x];
            uint16_t *o = &out[v * 256u];
            if (key->depth == 0u) {
                for (unsigned n = 64u; n != 0u; --n, o += 4) {
                    const uint32_t w = *p++;
                    const uint16_t a = clut[w & 15u], b = clut[(w >> 4u) & 15u], c = clut[(w >> 8u) & 15u], d = clut[w >> 12u];
                    o[0] = a; o[1] = b; o[2] = c; o[3] = d; all &= a & b & c & d;
                }
            } else if (key->depth == 1u) {
                for (unsigned n = 128u; n != 0u; --n, o += 2) {
                    const uint32_t w = *p++;
                    const uint16_t a = clut[w & 255u], b = clut[w >> 8u];
                    o[0] = a; o[1] = b; all &= a & b;
                }
            } else {
                for (unsigned n = 256u; n != 0u; --n) { const uint16_t a = hw_argb(*p++); *o++ = a; all &= a; }
            }
        }
        if (has_alpha) *has_alpha = all == 0u;
        return;
    }
    for (unsigned v = 0; v < 256u; ++v) {
        const unsigned wv = (v & ~wmy) | woy;
        const uint16_t *row = &gpu->vram[((key->page_y + wv) & 511u) * PSX_GPU_VRAM_WIDTH];
        for (unsigned u = 0; u < 256u; ++u) {
            const unsigned wu = (u & ~wmx) | wox;
            uint16_t c;
            if (key->depth == 0u) {
                const uint16_t w = row[(key->page_x + (wu >> 2u)) & 1023u];
                c = clut[(w >> ((wu & 3u) * 4u)) & 15u];
            } else if (key->depth == 1u) {
                const uint16_t w = row[(key->page_x + (wu >> 1u)) & 1023u];
                c = clut[(w >> ((wu & 1u) * 8u)) & 255u];
            } else {
                c = row[(key->page_x + wu) & 1023u];
            }
            if (key->depth == 2u) c = hw_argb(c);
            if (c == 0u) alpha = true;
            out[v * 256u + u] = c;
        }
    }
    if (has_alpha) *has_alpha = alpha;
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

static void hw_push(PsxGpu *gpu, PsxHwList *l, const PsxHwVertex *src, int n, unsigned tex, unsigned blend, bool clip)
{
    PsxHwVertex a[HW_MAXV], b[HW_MAXV];
    const PsxHwVertex *o = src;
    int cnt = n;
    if (clip) {
        /* cas courant : tout est deja dans la zone de dessin */
        bool inside = true;
        for (int i = 0; i < n && inside; ++i)
            inside = src[i].x >= (float)l->left && src[i].x <= (float)(l->right + 1) && src[i].y >= (float)l->top && src[i].y <= (float)(l->bottom + 1);
        clip = !inside;
    }
    if (clip) {
        cnt = hw_clip_edge(src, cnt, b, 0, (float)l->left, 1);   if (cnt < 3) return;
        cnt = hw_clip_edge(b, cnt, a, 0, (float)(l->right + 1), 0); if (cnt < 3) return;
        cnt = hw_clip_edge(a, cnt, b, 1, (float)l->top, 1);    if (cnt < 3) return;
        cnt = hw_clip_edge(b, cnt, a, 1, (float)(l->bottom + 1), 0); if (cnt < 3) return;
        o = a;
    }
    for (int i = 1; i + 1 < cnt; ++i) {
        PsxHwTri *t;
        if (l->count >= PSX_HW_MAX_TRIS) {
            /* liste pleine : on oublie la moitie la plus ancienne (en grande partie recouverte par la suite) */
            const unsigned keep = PSX_HW_MAX_TRIS / 2u;
            memmove(l->tri, l->tri + (l->count - keep), sizeof(PsxHwTri) * keep);
            l->count = keep;
            gpu->hw->dropped++;
        }
        l->stamp = ++gpu->hw->clock;
        t = &l->tri[l->count++];
        hw_vcopy(&t->v[0], &o[0]); hw_vcopy(&t->v[1], &o[i]); hw_vcopy(&t->v[2], &o[i + 1]);
        t->tex = (uint16_t)tex; t->blend = (uint8_t)blend;
        l->dirty = true; l->overwritten = 0u;
    }
}

static bool hw_too_big(const PsxHwVertex *v)
{
    const float d0 = v[0].x - v[1].x, d1 = v[1].x - v[2].x, d2 = v[2].x - v[0].x;
    const float e0 = v[0].y - v[1].y, e1 = v[1].y - v[2].y, e2 = v[2].y - v[0].y;
    if (fabsf(d0) > 1023.0f || fabsf(d1) > 1023.0f || fabsf(d2) > 1023.0f) return true;
    if (fabsf(e0) > 511.0f || fabsf(e1) > 511.0f || fabsf(e2) > 511.0f) return true;
    return false;
}

static void hw_vertex(PsxGpu *gpu, PsxHwVertex *v, uint32_t xy, uint32_t color)
{
    v->x = (float)(hw_sign_extend_11(xy) + gpu->draw_offset_x);
    v->y = (float)(hw_sign_extend_11(xy >> 16u) + gpu->draw_offset_y);
    v->u = v->v = 0.0f;
    v->r = (uint8_t)(color & 0xffu); v->g = (uint8_t)((color >> 8u) & 0xffu); v->b = (uint8_t)((color >> 16u) & 0xffu);
}

void psx_gpu_hw_flat_tri(PsxGpu *gpu)
{
    PsxHwVertex v[3];
    PsxHwList *l = hw_current(gpu);
    for (int i = 0; i < 3; ++i) hw_vertex(gpu, &v[i], gpu->parameters[i], gpu->command);
    if (hw_too_big(v)) return;
    hw_push(gpu, l, v, 3, 0u, (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, true);
}

void psx_gpu_hw_gouraud_tri(PsxGpu *gpu)
{
    PsxHwVertex v[3];
    PsxHwList *l = hw_current(gpu);
    hw_vertex(gpu, &v[0], gpu->parameters[0], gpu->command);
    hw_vertex(gpu, &v[1], gpu->parameters[2], gpu->parameters[1]);
    hw_vertex(gpu, &v[2], gpu->parameters[4], gpu->parameters[3]);
    if (hw_too_big(v)) return;
    hw_push(gpu, l, v, 3, 0u, (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, true);
}

void psx_gpu_hw_textured_tri(PsxGpu *gpu, bool modulate, bool semi, bool gouraud)
{
    PsxHwVertex v[3];
    PsxHwTexKey key;
    PsxHwList *l = hw_current(gpu);
    const uint32_t xy0 = gpu->parameters[0], uv0 = gpu->parameters[1];
    const uint32_t xy1 = gpu->parameters[gouraud ? 3u : 2u], uv1 = gpu->parameters[gouraud ? 4u : 3u];
    const uint32_t xy2 = gpu->parameters[gouraud ? 6u : 4u], uv2 = gpu->parameters[gouraud ? 7u : 5u];
    const uint32_t c1 = gouraud ? gpu->parameters[2] : gpu->command;
    const uint32_t c2 = gouraud ? gpu->parameters[5] : gpu->command;
    const unsigned tpage = uv1 >> 16u;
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
    hw_push(gpu, l, v, 3, hw_tex_index(l, &key), semi ? ((tpage >> 5u) & 3u) + 1u : 0u, true);
}

static void hw_quad(PsxGpu *gpu, PsxHwList *l, float x0, float y0, float x1, float y1, const PsxHwVertex *proto,
                    float u0, float v0, float u1, float v1, unsigned tex, unsigned blend, bool clip)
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
    const uint32_t xy = gpu->parameters[0];
    if (width == 0u || height == 0u) return;
    hw_vertex(gpu, &p, xy, gpu->command);
    hw_quad(gpu, l, p.x, p.y, p.x + (float)width, p.y + (float)height, &p, 0, 0, 0, 0, 0u,
            (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, true);
}

void psx_gpu_hw_textured_rect(PsxGpu *gpu, unsigned width, unsigned height, bool modulate, bool semi)
{
    PsxHwVertex p;
    PsxHwTexKey key;
    PsxHwList *l = hw_current(gpu);
    const uint32_t xy = gpu->parameters[0], uv = gpu->parameters[1];
    const unsigned tpage = gpu->draw_mode & 0x1fffu;
    const float bu = (float)(uv & 0xffu), bv = (float)((uv >> 8u) & 0xffu);
    if (width == 0u || height == 0u || ((gpu->draw_mode >> 7u) & 3u) == 3u) return;
    hw_vertex(gpu, &p, xy, modulate ? gpu->command : 0x808080u);
    hw_make_key(gpu, &key, tpage, uv >> 16u);
    hw_quad(gpu, l, p.x, p.y, p.x + (float)width, p.y + (float)height, &p, bu, bv, bu + (float)width, bv + (float)height,
            hw_tex_index(l, &key), semi ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, true);
}

void psx_gpu_hw_fill(PsxGpu *gpu, uint32_t command, uint32_t xy, uint32_t wh)
{
    PsxGpuHw *hw = gpu->hw;
    const unsigned x = (xy & 0x3ffu) & ~15u, y = (xy >> 16u) & 0x1ffu;
    const unsigned w = ((wh & 0x3ffu) + 15u) & ~15u, h = (wh >> 16u) & 0x1ffu;
    PsxHwVertex p;
    PsxHwList *target = NULL;
    psx_gpu_hw_vram_dirty(gpu, x, y, w, h);
    if (w == 0u || h == 0u) return;
    /* la liste dont la zone contient le coin du remplissage */
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        if (l->used && (int)x >= l->left && (int)x <= l->right && (int)y >= l->top && (int)y <= l->bottom) { target = l; break; }
    }
    if (!target) return;
    if (target->stale) { target->stale = false; target->count = 0u; target->ntex = 0u; target->overwritten = 0u; }
    memset(&p, 0, sizeof p);
    p.r = (uint8_t)(command & 0xffu); p.g = (uint8_t)((command >> 8u) & 0xffu); p.b = (uint8_t)((command >> 16u) & 0xffu);
    {
        /* seuls les pixels de la zone de dessin comptent : on borne au rectangle de la liste */
        float x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h);
        if (x0 < (float)target->left) x0 = (float)target->left;
        if (y0 < (float)target->top) y0 = (float)target->top;
        if (x1 > (float)(target->right + 1)) x1 = (float)(target->right + 1);
        if (y1 > (float)(target->bottom + 1)) y1 = (float)(target->bottom + 1);
        if (x1 > x0 && y1 > y0) hw_quad(gpu, target, x0, y0, x1, y1, &p, 0, 0, 0, 0, 0u, 0u, false);
    }
}
