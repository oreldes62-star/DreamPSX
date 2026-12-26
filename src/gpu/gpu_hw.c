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
    hw->shown = NULL;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Gestion des listes                                                                                              */

/* Avant de modifier la liste i : si c'est elle qui est affichee, lui donner un autre corps (keep : avec son contenu). */
/* Un corps de liste que personne n'utilise. */
static PsxHwList *hw_free_body(PsxGpuHw *hw, const PsxHwList *except)
{
    for (unsigned pass = 0u; pass < 2u; ++pass) {
        for (unsigned b = 0u; b < PSX_HW_BODIES; ++b) {
            PsxHwList *const c = &hw->body[b];
            bool busy = c == hw->shown || c == except;
            for (unsigned i = 0u; i < PSX_HW_LISTS; ++i) busy |= hw->list[i] == c || hw->list[i]->prev == c;
            if (!busy) return c;
        }
        for (unsigned i = 0u; i < PSX_HW_LISTS; ++i) hw->list[i]->prev = NULL;      /* plus de place : renoncer aux images precedentes */
    }
    return NULL;                                                    /* impossible : il y a deux corps de plus que de listes */
}

/* Donne a la liste i un corps modifiable (celui qui est affiche ne doit plus changer). */
static PsxHwList *hw_detach(PsxGpuHw *hw, unsigned i, bool keep)
{
    PsxHwList *const l = hw->list[i];
    PsxHwList *d;
    if (l != hw->shown) return l;
    d = hw_free_body(hw, NULL);
    memcpy(d, l, offsetof(PsxHwList, tex));
    if (keep) {
        memcpy(d->tex, l->tex, sizeof(PsxHwTexKey) * l->ntex);
        memcpy(d->box, l->box, sizeof(PsxHwTexBox) * l->ntex);
        memcpy(d->frozen, l->frozen, sizeof(bool) * l->ntex);
        memcpy(d->tri, l->tri, sizeof(PsxHwTri) * l->count);
    }
    hw->list[i] = d;
    return d;
}

static void hw_restart(PsxHwList *l)
{
    l->stale = false; l->skip = false; l->count = 0u; l->ntex = 0u; l->overwritten = 0u; l->prev = NULL;
    l->last_tex = 0u;
    l->zone_l = l->zone_t = 1024; l->zone_r = l->zone_b = -1;
    memset(l->full, 0, sizeof l->full);
    memset(l->cover, 0, sizeof l->cover);
    memset(l->tex_hash, 0, sizeof l->tex_hash);
}

typedef struct { int l, t, r, b; } HwRect;

static void hw_use_tex(PsxHwList *l, unsigned tex, unsigned u0, unsigned v0, unsigned u1, unsigned v1);
static unsigned hw_tex_index(PsxHwList *l, const PsxHwTexKey *k);

static HwRect hw_clip_area(const PsxGpu *gpu, const PsxHwList *l);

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

/* Une nouvelle image commence dans la liste : on repart de zero, en gardant l'ancienne de cote jusqu'a la publication (hw_settle). */
static PsxHwList *hw_writable(PsxGpuHw *hw, unsigned i)
{
    PsxHwList *l = hw->list[i];
    if (l->stale) {
        PsxHwList *const d = hw_free_body(hw, l);
        memcpy(d, l, offsetof(PsxHwList, prev));
        l->prev = NULL;
        hw->list[i] = d;
        hw_restart(d);
        d->prev = l;
        return d;
    }
    return l == hw->shown ? hw_detach(hw, i, true) : l;
}

/* Le jeu commence une image dans la liste l (l->stale) : faut-il la sauter ? */
#define HW_SKIP_MIN_PRIMS 250u           /* en dessous, le gain ne vaut pas le risque de manquer un dessin fait une seule fois */
static bool hw_skip_image(PsxGpuHw *hw, PsxHwList *l)
{
    if (l->skip) return true;
    if (!l->stale) return false;
    {
        const bool every_vblank = hw->vblanks - hw->last_start <= 1u;
        l->skip = hw->allow_skip && every_vblank && !hw->last_skipped && hw->shown_valid && hw->shown->count >= HW_SKIP_MIN_PRIMS &&
                  l->count >= HW_SKIP_MIN_PRIMS && !l->vram_bg && (int32_t)(hw->vblanks - hw->no_skip_before) >= 0;
        hw->last_start = hw->vblanks;
        hw->last_skipped = l->skip;
    }
    return l->skip;
}
static inline bool hw_skipped(PsxGpu *gpu)
{
    PsxHwList *const l = gpu->hw->list[gpu->hw->cur];
    return (l->skip || l->stale) && hw_skip_image(gpu->hw, l);
}
#define HW_SKIPPED(gpu) hw_skipped(gpu)

static void hw_zone_add(PsxHwList *l, const HwRect *r);
static inline PsxHwList *hw_current(PsxGpu *gpu)
{
    PsxHwList *const l = gpu->hw->list[gpu->hw->cur];
    if (!l->stale && l != gpu->hw->shown) return l;
    {
        PsxHwList *const d = hw_writable(gpu->hw, (unsigned)gpu->hw->cur);
        const HwRect c = { gpu->hw->clip_l, gpu->hw->clip_t, gpu->hw->clip_r, gpu->hw->clip_b };
        hw_zone_add(d, &c);
        return d;
    }
}

/* Zone utilisee par l'image en cours : union des zones de dessin et des effacements. */
static void hw_zone_add(PsxHwList *l, const HwRect *r)
{
    if (r->l < l->zone_l) l->zone_l = r->l;
    if (r->t < l->zone_t) l->zone_t = r->t;
    if (r->r > l->zone_r) l->zone_r = r->r;
    if (r->b > l->zone_b) l->zone_b = r->b;
}

/* Recalcule la liste visee et la zone de decoupe apres un changement de zone, de decalage ou d'affichage. */
static void hw_target(PsxGpu *gpu)
{
    PsxGpuHw *const hw = gpu->hw;
    hw->cur = hw_select(gpu); hw->cur_valid = true;
    if (hw->cur >= 0) {
        PsxHwList *const l = hw->list[hw->cur];
        const HwRect c = hw_clip_area(gpu, l);
        hw->clip_l = c.l; hw->clip_t = c.t; hw->clip_r = c.r; hw->clip_b = c.b;
        if (!l->stale) hw_zone_add(l, &c);
    }
}

bool psx_gpu_hw_capture(PsxGpu *gpu)
{
    PsxGpuHw *const hw = gpu->hw;
    if (hw->cur_valid && hw->cur >= 0) return true;
    if (!hw->cur_valid) hw_target(gpu);
    if (hw->cur >= 0) {
        return true;
    }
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
    if (hw->display >= 0 && hw->display != i) { hw->list[hw->display]->stale = true; hw->list[hw->display]->skip = false; }
    hw->display = i;
    l = hw->list[i];
    l->confirmed = true;
    if (l->right - l->left != d.r - d.l || l->bottom - l->top != d.b - d.t) { l->zone_l = l->zone_t = 1024; l->zone_r = l->zone_b = -1; }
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
    hw->shown = l;                                                  /* le corps de l'image d'avant se libere tout seul (hw_free_body) */
    hw->shown_valid = true;
    hw->shown_serial++;
}

/* Ajoute la surface opaque d'une primitive (bornes incluses, deja limitees au tampon) aux cases de la grille. */
static void hw_cover(PsxHwList *l, int x0, int y0, int x1, int y1, float area)
{
    int c0, c1, r0, r1;
    if (x0 < l->left) x0 = l->left;
    if (y0 < l->top) y0 = l->top;
    if (x1 > l->right) x1 = l->right;
    if (y1 > l->bottom) y1 = l->bottom;
    if (x1 < x0 || y1 < y0) return;
    x0 -= l->left; x1 -= l->left; y0 -= l->top; y1 -= l->top;
    c0 = x0 >> 6; c1 = x1 >> 6; r0 = y0 >> 4; r1 = y1 >> 4;
    if (c1 >= (int)PSX_HW_COLS) c1 = (int)PSX_HW_COLS - 1;
    if (r1 >= (int)PSX_HW_ROWS) r1 = (int)PSX_HW_ROWS - 1;
    if (c0 == c1 && r0 == r1) { l->cover[r0][c0] += area; return; }
    {
        float density = area / ((float)(x1 - x0 + 1) * (float)(y1 - y0 + 1));
        if (density > 1.0f) density = 1.0f;
        for (int r = r0; r <= r1; ++r) {
            const int a = y0 > r * 16 ? y0 : r * 16, b = y1 < r * 16 + 15 ? y1 : r * 16 + 15;
            const float h = density * (float)(b - a + 1);
            for (int c = c0; c <= c1; ++c) {
                const int p = x0 > c * 64 ? x0 : c * 64, q = x1 < c * 64 + 63 ? x1 : c * 64 + 63;
                l->cover[r][c] += h * (float)(q - p + 1);
            }
        }
    }
}

/* Cases que la nouvelle image laisse (presque) vides alors que la precedente (NULL : aucune) y avait quelque chose. Rend leur nombre et note
 * dans l->full celles qui sont remplies. Une case a moitie vide dans les deux images (bord d'un decor) n'a rien a reprendre.
 * Les comptes se font dans la zone utilisee par l'image : ce qui en depasse (bandes noires) est garde par hw_settle. */
static unsigned hw_uncovered(PsxHwList *l, const PsxHwList *old, uint32_t *rows, unsigned *holes)
{
    const int width = l->right - l->left + 1, height = l->bottom - l->top + 1;
    unsigned n = 0u;
    *holes = 0u;
    for (unsigned r = 0u; r < PSX_HW_ROWS; ++r) {
        uint32_t full = 0u, need = 0u;
        if ((int)r * 16 < height)
            for (unsigned c = 0u; (int)c * 64 < width && c < PSX_HW_COLS; ++c) {
                if (l->cover[r][c] >= 512.0f) { full |= 1u << c; continue; }
                {
                    int x0 = l->left + (int)c * 64, y0 = l->top + (int)r * 16, x1 = x0 + 63, y1 = y0 + 15;
                    if (x0 < l->zone_l) x0 = l->zone_l;
                    if (y0 < l->zone_t) y0 = l->zone_t;
                    if (x1 > l->zone_r) x1 = l->zone_r;
                    if (y1 > l->zone_b) y1 = l->zone_b;
                    if (x1 > l->right) x1 = l->right;
                    if (y1 > l->bottom) y1 = l->bottom;
                    if (x1 < x0 || y1 < y0) {                       /* case hors de la zone de cette image : tout garder */
                        if (old && old->cover[r][c] > 0.0f) { need |= 1u << c; ++n; }
                        continue;
                    }
                    if (l->cover[r][c] >= 0.5f * (float)(x1 - x0 + 1) * (float)(y1 - y0 + 1)) { full |= 1u << c; continue; }
                    ++*holes;
                    if (old && (((old->full[r] >> c) & 1u) || (l->cover[r][c] == 0.0f && old->cover[r][c] > 0.0f))) { need |= 1u << c; ++n; }
                }
            }
        l->full[r] = full;
        rows[r] = need;
    }
    return n;
}


/* La console ne redessine pas toujours tout : ce que la nouvelle image ne recouvre pas est repris de la precedente (Tekken 3 : la bande des
 * portraits, dessinee une seule fois). Sans cases vides, le cas courant, il n'y a rien a faire. */
#define HW_KEEP_MAX 1500u
/* Les cases vides laissent-elles voir autre chose que du noir dans la VRAM ? (un pixel sur huit, une ligne sur quatre) */
static bool hw_background_visible(const PsxGpu *gpu, const PsxHwList *l)
{
    for (unsigned r = 0u; r < PSX_HW_ROWS; ++r) {
        for (int y = l->top + (int)r * 16; y < l->top + (int)r * 16 + 16 && y <= l->bottom; y += 4)
            for (unsigned c = 0u; c < PSX_HW_COLS; ++c) {
                if ((l->full[r] >> c) & 1u) continue;
                for (int x = l->left + (int)c * 64; x < l->left + (int)c * 64 + 64 && x <= l->right; x += 8)
                    if (gpu->vram[(unsigned)y * PSX_GPU_VRAM_WIDTH + (unsigned)x] & 0x7fffu) return true;
            }
    }
    return false;
}

/* Tous les sommets, couleurs et textures comprises : en fin de manche Tekken 3 empile des centaines de polygones au meme endroit,
 * et une empreinte faite des seules positions rendait la recherche quadratique (300 ms). */
static inline unsigned hw_prim_hash(const PsxHwTri *t)
{
    const unsigned char *const p = (const unsigned char *)t->v;
    uint32_t h = t->n;
    for (size_t i = 0u; i < sizeof t->v[0] * t->n; i += 4u) { uint32_t w; memcpy(&w, p + i, 4u); h = ((h << 5) | (h >> 27)) ^ w; h += h >> 13; }
    return (h ^ (h >> 11) ^ (h >> 22)) & 1023u;
}

static void hw_settle(const PsxGpu *gpu, PsxHwList *l)
{
    static uint16_t kept[HW_KEEP_MAX], chain[PSX_HW_MAX_TRIS], head[1024];
    PsxHwList *const old = l->prev;
    uint32_t rows[PSX_HW_ROWS], wanted[PSX_HW_ROWS], rim[PSX_HW_ROWS];      /* rim : cases en partie hors de la zone redessinee */
    unsigned n = 0u, fresh, holes, black = 0u;
    l->prev = NULL;
    fresh = hw_uncovered(l, old, rows, &holes);
    if (l->vram_bg && !l->uploaded && (holes == 0u || !hw_background_visible(gpu, l))) l->vram_bg = false;
    if (fresh == 0u && (!old || (old->zone_l >= l->zone_l && old->zone_t >= l->zone_t && old->zone_r <= l->zone_r && old->zone_b <= l->zone_b))) return;
    if (!old || old->count == 0u) return;
    memcpy(wanted, rows, sizeof wanted);
    for (int q = 0; q < (int)PSX_HW_ROWS; ++q) {
        const int y0 = l->top + q * 16, y1 = y0 + 15 < l->bottom ? y0 + 15 : l->bottom;
        rim[q] = 0u;
        for (int c = 0; y0 <= l->bottom && c < (int)PSX_HW_COLS; ++c) {
            const int x0 = l->left + c * 64, x1 = x0 + 63 < l->right ? x0 + 63 : l->right;
            if (x0 <= l->right && old->cover[q][c] > 0.0f && (x0 < l->zone_l || y0 < l->zone_t || x1 > l->zone_r || y1 > l->zone_b)) rim[q] |= 1u << c;
        }
    }
    memset(head, 0, sizeof head);
    for (unsigned i = 0u; i < l->count; ++i) { const unsigned h = hw_prim_hash(&l->tri[i]); chain[i] = head[h]; head[h] = (uint16_t)(i + 1u); }
    for (unsigned i = old->count; i-- > 0u && n < HW_KEEP_MAX && l->count + n < PSX_HW_MAX_TRIS; ) {
        const PsxHwTri *const t = &old->tri[i];
        float x0 = t->v[0].x, x1 = x0, y0 = t->v[0].y, y1 = y0;
        int c0, c1, r0, r1;
        bool need = false;
        for (unsigned k = 1u; k < t->n; ++k) {
            if (t->v[k].x < x0) x0 = t->v[k].x;
            if (t->v[k].x > x1) x1 = t->v[k].x;
            if (t->v[k].y < y0) y0 = t->v[k].y;
            if (t->v[k].y > y1) y1 = t->v[k].y;
        }
        if (x0 < (float)l->left) x0 = (float)l->left;
        if (y0 < (float)l->top) y0 = (float)l->top;
        if (x1 > (float)(l->right + 1)) x1 = (float)(l->right + 1);
        if (y1 > (float)(l->bottom + 1)) y1 = (float)(l->bottom + 1);
        if ((x1 - x0) * (y1 - y0) <= 4.0f) continue;                /* point isole (Tekken 3 en pose un dans le coin a chaque image) */
        c0 = (int)x0 - l->left; c1 = (int)x1 - 1 - l->left; r0 = (int)y0 - l->top; r1 = (int)y1 - 1 - l->top;
        if (c1 < 0 || r1 < 0 || c0 > l->right - l->left || r0 > l->bottom - l->top) continue;
        c0 = c0 < 0 ? 0 : c0 >> 6; r0 = r0 < 0 ? 0 : r0 >> 4; c1 >>= 6; r1 >>= 4;
        if (c1 >= (int)PSX_HW_COLS) c1 = (int)PSX_HW_COLS - 1;
        if (r1 >= (int)PSX_HW_ROWS) r1 = (int)PSX_HW_ROWS - 1;
        {
            const bool out = (int)x0 < l->zone_l || (int)y0 < l->zone_t || (int)x1 - 1 > l->zone_r || (int)y1 - 1 > l->zone_b;
            for (int r = r0; r <= r1 && !need; ++r) need = (((rows[r] | (out ? rim[r] : 0u)) >> c0) & ((2u << (c1 - c0)) - 1u)) != 0u;
        }
        if (!need) continue;
        if (t->n == 4u && t->blend == 0u && t->tex == 0u && t->v[0].y == t->v[1].y && t->v[2].y == t->v[3].y && t->v[0].x == t->v[2].x && t->v[1].x == t->v[3].x) {
            /* rectangle uni : ce qui est dessous dans les cases entierement recouvertes ne se voit plus (on va du plus recent au plus ancien) */
            for (int r = r0; r <= r1; ++r)
                for (int c = c0; c <= c1; ++c) {
                    const int left = l->left + c * 64, top = l->top + r * 16;
                    const int right = left + 63 < l->right ? left + 63 : l->right, bottom = top + 15 < l->bottom ? top + 15 : l->bottom;
                    if ((int)x0 <= left && (int)y0 <= top && (int)x1 - 1 >= right && (int)y1 - 1 >= bottom) { rows[r] &= ~(1u << c); rim[r] &= ~(1u << c); }
                }
        }
        for (unsigned k = head[hw_prim_hash(t)]; k != 0u && need; k = chain[k - 1u]) {       /* redessine a l'identique */
            const PsxHwTri *const f = &l->tri[k - 1u];
            if (f->n == t->n && (f->tex != 0u) == (t->tex != 0u) && memcmp(f->v, t->v, sizeof t->v[0] * t->n) == 0) need = false;
        }
        if (!need) continue;
        kept[n++] = (uint16_t)i;
        if (t->tex == 0u && t->blend == 0u) {
            unsigned c = 0u;
            for (unsigned k = 0u; k < t->n; ++k) c |= t->v[k].r | t->v[k].g | t->v[k].b;
            if (c == 0u) ++black;
        }
    }
    if (n == black && !l->vram_bg) return;                          /* rien, ou seulement des bandes noires : c'est deja la couleur du fond */
    for (unsigned r = 0u; r < PSX_HW_ROWS; ++r) {
        l->full[r] |= wanted[r];
        for (unsigned c = 0u; c < PSX_HW_COLS; ++c) if ((wanted[r] >> c) & 1u) l->cover[r][c] = old->cover[r][c];
    }
    if (old->zone_l < l->zone_l) l->zone_l = old->zone_l;
    if (old->zone_t < l->zone_t) l->zone_t = old->zone_t;
    if (old->zone_r > l->zone_r) l->zone_r = old->zone_r;
    if (old->zone_b > l->zone_b) l->zone_b = old->zone_b;
    memmove(l->tri + n, l->tri, sizeof(PsxHwTri) * l->count);
    l->count += n;
    fresh = l->ntex;
    for (unsigned i = 0u; i < n; ++i) {
        PsxHwTri *const d = &l->tri[i];
        *d = old->tri[kept[n - 1u - i]];
        if (d->tex != 0u) {
            const unsigned o = d->tex - 1u, before = l->ntex, t = hw_tex_index(l, &old->tex[o]);
            if (l->ntex != before) l->frozen[t - 1u] = true;
            if (t > fresh || l->frozen[t - 1u]) l->frozen[t - 1u] = true;
            hw_use_tex(l, t, old->box[o].u0, old->box[o].v0, old->box[o].u1, old->box[o].v1);
            d->tex = (uint16_t)t;
        }
    }
}

void psx_gpu_hw_scanline(PsxGpu *gpu, bool vblank)
{
    PsxGpuHw *hw;
    PsxHwList *l;
    if (!gpu || !gpu->hw) return;
    hw = gpu->hw;
    if (!vblank || hw->prev_vblank) { hw->prev_vblank = vblank; return; }
    hw->prev_vblank = true;
    hw->vblanks++;
    if (hw->display < 0) psx_gpu_hw_display_changed(gpu);
    l = hw->list[hw->display];
    if (l->skip) { if (hw->cur == hw->display) l->skip = false; return; }       /* rien de nouveau a montrer */
    if (l->count == 0u || (gpu->display.mode & 0x10u) != 0u) { hw->shown_valid = false; l->uploaded = false; return; }
    if (l->dirty || !hw->shown_valid) {
        l->disp_x = (int)gpu->display.start_x; l->disp_y = (int)gpu->display.start_y;
        if (l->dirty) hw_settle(gpu, l);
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
    l->frozen[l->ntex] = false;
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
            PsxHwVertex c = *a;
            c.x = a->x + (b->x - a->x) * t; c.y = a->y + (b->y - a->y) * t;
            c.u = a->u + (b->u - a->u) * t; c.v = a->v + (b->v - a->v) * t;
            c.r = (uint8_t)(a->r + ((int)b->r - (int)a->r) * t + 0.5f);
            c.g = (uint8_t)(a->g + ((int)b->g - (int)a->g) * t + 0.5f);
            c.b = (uint8_t)(a->b + ((int)b->b - (int)a->b) * t + 0.5f);
            if (axis) c.y = bound; else c.x = bound;                /* exactement sur le bord */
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
        l->count = keep;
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
        /* ne decouper que contre les bords vraiment depasses (aucun dans le cas courant) */
        const float l0 = (float)area->l, r0 = (float)(area->r + 1), t0 = (float)area->t, b0 = (float)(area->b + 1);
        unsigned out = 0u;
        for (int i = 0; i < n; ++i) out |= (src[i].x < l0 ? 1u : 0u) | (src[i].x > r0 ? 2u : 0u) | (src[i].y < t0 ? 4u : 0u) | (src[i].y > b0 ? 8u : 0u);
        PsxHwVertex *spare = b, *used = a;
#define HW_CUT(bit, axis, bound, greater) \
        if (out & (bit)) { PsxHwVertex *const d_ = spare; cnt = hw_clip_edge(o, cnt, d_, axis, bound, greater); if (cnt < 3) return; spare = used; used = d_; o = d_; }
        HW_CUT(1u, 0, l0, 1) HW_CUT(2u, 0, r0, 0) HW_CUT(4u, 1, t0, 1) HW_CUT(8u, 1, b0, 0)
#undef HW_CUT
    }
    for (int i = 1; i + 1 < cnt; i += 2) {
        PsxHwTri *const t = hw_new_prim(gpu, l);
        const bool quad = i + 2 < cnt;
        hw_vcopy(&t->v[0], &o[0]); hw_vcopy(&t->v[1], &o[i]);
        if (quad) { hw_vcopy(&t->v[2], &o[i + 2]); hw_vcopy(&t->v[3], &o[i + 1]); } else hw_vcopy(&t->v[2], &o[i + 1]);
        t->tex = (uint16_t)tex; t->blend = (uint8_t)blend; t->n = quad ? 4u : 3u;
        if (!blend) {
            float x0 = o[0].x, x1 = x0, y0 = o[0].y, y1 = y0, area2 = 0.0f;
            for (int k = i; k <= i + (quad ? 2 : 1); ++k) {
                if (o[k].x < x0) x0 = o[k].x;
                if (o[k].x > x1) x1 = o[k].x;
                if (o[k].y < y0) y0 = o[k].y;
                if (o[k].y > y1) y1 = o[k].y;
                if (k > i) area2 += fabsf((o[k - 1].x - o[0].x) * (o[k].y - o[0].y) - (o[k].x - o[0].x) * (o[k - 1].y - o[0].y));
            }
            hw_cover(l, (int)x0, (int)y0, (int)x1 - 1, (int)y1 - 1, area2 * 0.5f);
        }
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

/* Couleur 00BBGGRR rangee d'un coup (petit-boutiste), le quatrieme octet est inutilise. */
static inline void hw_color(PsxHwVertex *v, uint32_t color)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    *(uint32_t __attribute__((may_alias)) *)(void *)&v->r = color & 0xffffffu;
#else
    v->r = (uint8_t)color; v->g = (uint8_t)(color >> 8u); v->b = (uint8_t)(color >> 16u);
#endif
}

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

/* La texture est-elle prise dans une image dessinee par le PowerVR ? Cette image n'existe pas dans la VRAM de la PS1, qui y est restee noire. */
static __attribute__((noinline)) bool hw_reads_screen(const PsxGpuHw *hw, uint32_t tpage, unsigned u0, unsigned v0, unsigned u1, unsigned v1)
{
    const int x = (int)(tpage & 15u) * 64, y = (int)((tpage >> 4u) & 1u) * 256;
    for (unsigned i = 0u; i < PSX_HW_LISTS; ++i) {
        const PsxHwList *const l = hw->list[i];
        if (l->used && l->confirmed && !l->vram_bg && l->count != 0u && x + (int)u0 >= l->left && x + (int)u1 <= l->right &&
            y + (int)v0 >= l->top && y + (int)v1 <= l->bottom + 16) return true;
    }
    return false;
}

/* Recopiee pour chaque genre de polygone (n, gouraud, textured constants) : pas de question a se poser a chaque sommet. */
static inline __attribute__((always_inline)) bool hw_poly(PsxGpu *gpu, const uint32_t *w, const unsigned n, const bool gouraud, const bool textured)
{
    const uint32_t first = w[0], op = first >> 24u;
    const bool raw = textured && (op & 1u) != 0u;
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
    if (HW_SKIPPED(gpu)) return true;
    area.l = gpu->hw->clip_l; area.t = gpu->hw->clip_t; area.r = gpu->hw->clip_r; area.b = gpu->hw->clip_b;
    if (x1 < area.l || x0 > area.r || y1 < area.t || y0 > area.b) return true;
    l = hw_current(gpu);
    if (op & 2u) blend = ((gpu->draw_mode >> 5u) & 3u) + 1u;
    if (textured) {
        const uint32_t page = (uv[1] & 0xffff0000u) | (uv[0] >> 16u), tpage_word = uv[1] >> 16u;
        const uint32_t window = gpu->texture_window_mask_x | (uint32_t)gpu->texture_window_mask_y << 8u | (uint32_t)gpu->texture_window_offset_x << 16u | (uint32_t)gpu->texture_window_offset_y << 24u;
        unsigned u0 = uv[0] & 255u, u1 = u0, v0 = (uv[0] >> 8u) & 255u, v1 = v0;
        for (unsigned i = 1u; i < n; ++i) {
            const unsigned u = uv[i] & 255u, v = (uv[i] >> 8u) & 255u;
            if (u < u0) u0 = u; else if (u > u1) u1 = u;
            if (v < v0) v0 = v; else if (v > v1) v1 = v;
        }
        /* Cristal de sauvegarde de Tomb Raider : ses facettes refletent l'ecran. Elles deviennent du verre teinte, plus ou moins clair selon l'endroit
         * vise par la texture. (Les formes qui couvrent l'ecran, elles, sont des effets d'un autre genre : inchangees.) */
        if (((tpage_word >> 7u) & 3u) == 2u && !raw && x1 - x0 < 256 && y1 - y0 < 160 && hw_reads_screen(gpu->hw, tpage_word, u0, v0, u1, v1)) {
            PsxHwVertex g[4];
            for (unsigned i = 0u; i < n; ++i) {
                const int v = (int)((uv[i] >> 8u) & 255u) - 128;
                const uint32_t shade = (300u - (uint32_t)(v < 0 ? -v : v)) * (170u + ((uv[i] & 255u) >> 1u)) >> 8u;      /* clair au milieu, sombre aux pointes */
                uint32_t q[3];
                for (unsigned k = 0u; k < 3u; ++k) { const uint32_t p = (c[i] >> (8u * k)) & 255u; q[k] = p * p * shade >> 16u; if (q[k] > 255u) q[k] = 255u; }
                g[i].x = (float)x[i]; g[i].y = (float)y[i]; g[i].u = g[i].v = 0.0f;
                hw_color(&g[i], q[0] | q[1] << 8u | q[2] << 16u);
            }
            hw_push(gpu, l, g, 3, 0u, 1u, &area);
            if (n == 4u) hw_push(gpu, l, g + 1, 3, 0u, 1u, &area);
            return true;
        }
        if (l->last_tex != 0u && l->last_page == page && l->last_window == window) tex = l->last_tex;
        else {
            PsxHwTexKey key;
            hw_make_key(gpu, &key, uv[1] >> 16u, uv[0] >> 16u);
            tex = hw_tex_index(l, &key);
            l->last_page = page; l->last_window = window; l->last_tex = tex;
        }
        {
            PsxHwTexBox *const box = &l->box[tex - 1u];
            if (u0 < box->u0) box->u0 = (uint16_t)u0;
            if (v0 < box->v0) box->v0 = (uint16_t)v0;
            if (u1 >= box->u1) box->u1 = (uint16_t)(u1 + 1u);
            if (v1 >= box->v1) box->v1 = (uint16_t)(v1 + 1u);
        }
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
            hw_color(&v[i], color);
        }
        if (cut) {
            hw_push(gpu, l, tmp, 3, tex, blend, &area);
            if (n == 4u) hw_push(gpu, l, tmp + 1, 3, tex, blend, &area);
        } else if (!blend) {
            int s2 = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
            if (s2 < 0) s2 = -s2;
            if (n == 4u) { const int q = (x[2] - x[1]) * (y[3] - y[1]) - (x[3] - x[1]) * (y[2] - y[1]); s2 += q < 0 ? -q : q; }
            if (x0 >= area.l && y0 >= area.t && x1 <= area.r && y1 <= area.b) hw_cover(l, x0, y0, x1 - 1, y1 - 1, (float)s2 * 0.5f);
            else {                                                  /* depasse : garder la meme densite dans la partie visible */
                const float whole = (float)(x1 - x0) * (float)(y1 - y0);
                if (x0 < area.l) x0 = area.l;
                if (y0 < area.t) y0 = area.t;
                if (x1 > area.r + 1) x1 = area.r + 1;
                if (y1 > area.b + 1) y1 = area.b + 1;
                if (whole > 0.0f) hw_cover(l, x0, y0, x1 - 1, y1 - 1, (float)s2 * 0.5f / whole * (float)(x1 - x0) * (float)(y1 - y0));
            }
        }
    }
    return true;
}

static bool hw_poly_f3(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 3u, false, false); }
static bool hw_poly_ft3(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 3u, false, true); }
static bool hw_poly_f4(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 4u, false, false); }
static bool hw_poly_ft4(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 4u, false, true); }
static bool hw_poly_g3(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 3u, true, false); }
static bool hw_poly_gt3(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 3u, true, true); }
static bool hw_poly_g4(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 4u, true, false); }
static bool hw_poly_gt4(PsxGpu *gpu, const uint32_t *w) { return hw_poly(gpu, w, 4u, true, true); }

bool psx_gpu_hw_poly(PsxGpu *gpu, const uint32_t *w)
{
    static bool (*const kind[8])(PsxGpu *, const uint32_t *) = {     /* bits texture, quad, Gouraud */
        hw_poly_f3, hw_poly_ft3, hw_poly_f4, hw_poly_ft4, hw_poly_g3, hw_poly_gt3, hw_poly_g4, hw_poly_gt4
    };
    return kind[(w[0] >> 26u) & 7u](gpu, w);
}

void psx_gpu_hw_flat_tri(PsxGpu *gpu)
{
    if (HW_SKIPPED(gpu)) return;
    PsxHwVertex v[3];
    PsxHwList *l = hw_current(gpu);
    const HwRect area = hw_clip_area(gpu, l);
    for (int i = 0; i < 3; ++i) hw_vertex(gpu, &v[i], gpu->parameters[i], gpu->command);
    if (hw_too_big(v)) return;
    hw_push(gpu, l, v, 3, 0u, (gpu->command & (1u << 25u)) ? ((gpu->draw_mode >> 5u) & 3u) + 1u : 0u, &area);
}

void psx_gpu_hw_gouraud_tri(PsxGpu *gpu)
{
    if (HW_SKIPPED(gpu)) return;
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
    if (HW_SKIPPED(gpu)) return;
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
    if (HW_SKIPPED(gpu)) return;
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
    if (HW_SKIPPED(gpu)) return;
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
        if (w > 2u) {                           /* le jeu copie des images par-dessus la scene : ne plus rien sauter pendant deux secondes */
            hw->no_skip_before = hw->vblanks + 120u;
            l->skip = false;
        } else if (l->skip) continue;
        sum = l->overwritten + (uint32_t)o;
        if ((l->count == 0u && !l->prev) || (float)sum >= hw_list_area(l) * 0.8f) {
            if (l->count != 0u) { l = hw_detach(hw, i, false); hw_restart(l); }
            l->vram_bg = true; l->uploaded = true; l->overwritten = 0u;
            continue;
        }
        if (w <= 2u) continue;                  /* simple nettoyage du bord (Tekken 3, a chaque image) : invisible, et cher a dessiner */
        l = hw_writable(hw, i);
        {
            const HwRect c = { l->left, l->top, l->right, l->bottom };
            const PsxHwVertex p = { 0, 0, 0, 0, 0x80u, 0x80u, 0x80u };
            hw_zone_add(l, &r);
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
    if (HW_SKIPPED(gpu)) return;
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

static uint32_t hw_tiles_sum(const PsxGpuHw *hw, unsigned x, unsigned y, unsigned w, unsigned h)
{
    unsigned c1 = (x + w - 1u) / 64u, r1 = (y + h - 1u) / 32u;
    uint32_t sum = 0u;
    if (c1 > 15u) c1 = 15u;
    if (r1 > 15u) r1 = 15u;
    for (unsigned r = y / 32u; r <= r1; ++r) for (unsigned c = x / 64u; c <= c1; ++c) sum += hw->tile_gen[r * 16u + c];
    return sum;
}

bool psx_gpu_hw_fill(PsxGpu *gpu, uint32_t command, uint32_t xy, uint32_t wh, uint16_t color)
{
    PsxGpuHw *hw = gpu->hw;
    const unsigned x = (xy & 0x3ffu) & ~15u, y = (xy >> 16u) & 0x1ffu;
    const unsigned w = ((wh & 0x3ffu) + 15u) & ~15u, h = (wh >> 16u) & 0x1ffu;
    const HwRect r = { (int)x, (int)y, (int)(x + w) - 1, (int)(y + h) - 1 };
    PsxHwVertex p;
    bool known = false;
    if (w == 0u || h == 0u) return false;
    xy = x | y << 16; wh = w | h << 16;
    for (unsigned i = 0u; i < 4u && !known; ++i)          /* les compteurs ne font que monter : meme somme, rien n'a ete ecrit depuis */
        known = hw->filled[i].valid && hw->filled[i].xy == xy && hw->filled[i].wh == wh && hw->filled[i].color == color &&
                hw->filled[i].sum == hw_tiles_sum(hw, x, y, w, h);
    if (!known) {
        unsigned i = 0u;
        while (i < 4u && !(hw->filled[i].valid && hw->filled[i].xy == xy && hw->filled[i].wh == wh)) ++i;
        if (i == 4u) { i = hw->filled_next; hw->filled_next = (i + 1u) & 3u; }
        psx_gpu_hw_texture_dirty(gpu, x, y, w, h);
        hw->filled[i].xy = xy; hw->filled[i].wh = wh; hw->filled[i].color = color; hw->filled[i].valid = true;
        hw->filled[i].sum = hw_tiles_sum(hw, x, y, w, h);
    }
    if (!hw->cur_valid) hw_target(gpu);      /* premier effacement d'un nouveau tampon */
    memset(&p, 0, sizeof p);
    p.r = (uint8_t)(command & 0xffu); p.g = (uint8_t)((command >> 8u) & 0xffu); p.b = (uint8_t)((command >> 16u) & 0xffu);
    for (unsigned i = 0; i < PSX_HW_LISTS; ++i) {
        PsxHwList *l = hw->list[i];
        const int64_t o = l->used ? hw_overlap(&r, l) : 0;
        if (o == 0) continue;
        if (hw_skip_image(hw, l)) continue;
        if ((float)o >= hw_list_area(l) * 0.85f) { l = hw_detach(hw, i, false); hw_restart(l); l->vram_bg = false; }
        else l = hw_writable(hw, i);
        {
            const HwRect c = { l->left, l->top, l->right, l->bottom };
            hw_zone_add(l, &r);
            hw_quad(gpu, l, (float)r.l, (float)r.t, (float)(r.r + 1), (float)(r.b + 1), &p, 0, 0, 0, 0, 0u, 0u, &c);
        }
    }
    return known;
}
