/*
 * Sortie video PowerVR : les triangles captures par le GPU PS1 (src/gpu/gpu_hw.c) sont dessines par le PowerVR.
 * - Ordre de dessin : Z croissant avec l'indice du triangle (z = 0.001 + i*1e-5, comparaison GREATER).
 * - Triangles opaques -> liste OP ; textures avec texels transparents -> liste PT ; semi-transparents -> liste TR.
 * - Textures PS1 decodees depuis la VRAM logicielle en ARGB1555 : seulement la partie utilisee de chaque page (16x8 a 256x256),
 *   gardee dans un cache (versions suivies, les plus anciennes sont remplacees).
 * - Si aucune liste n'est disponible : l'image de la VRAM logicielle est affichee comme texture plein ecran.
 */
#include <kos.h>
#include <dc/pvr.h>
#include <string.h>
#include <stdio.h>
#include "hw_pvr.h"
#include "dreampsx/gpu_hw.h"

#define TEX_SLOTS 768u
#define TEX_HASH  1024u
#define FB_TEX_W 1024u
#define FB_TEX_H 512u

typedef struct {
    bool used;
    PsxHwTexKey key;
    uint32_t version;
    uint32_t frame;      /* derniere image ou ce slot a servi */
    bool alpha, semi;    /* texels transparents ; texels semi-transparents */
    uint16_t u0, v0, w, h;
    float ku, kv;        /* 1/w, 1/h */
    int16_t next;        /* chaine de hachage */
    uint8_t hdr_for, hdr_pass;   /* en-tete PowerVR deja prepare : melange + 1 (0 = aucun), liste */
    pvr_poly_hdr_t hdr;
    pvr_ptr_t mem;
} TexSlot;

static PsxGpuHw g_hw;
static TexSlot g_slot[TEX_SLOTS];
static int16_t g_hash[TEX_HASH];           /* numero de slot + 1 */
static uint32_t g_frame;
static uint16_t g_decode[256u * 256u] __attribute__((aligned(32)));
static uint16_t g_fb_stage[FB_TEX_W * FB_TEX_H] __attribute__((aligned(32)));
static pvr_ptr_t g_fb_tex, g_txt_tex;
static uint16_t g_txt_buf[512u * 128u] __attribute__((aligned(32)));
static char g_txt_prev[4][80];
static bool g_txt_ready;

static bool key_eq(const PsxHwTexKey *a, const PsxHwTexKey *b)
{
    return a->page_x == b->page_x && a->page_y == b->page_y && a->clut == b->clut && a->depth == b->depth &&
           a->win_mask_x == b->win_mask_x && a->win_mask_y == b->win_mask_y &&
           a->win_off_x == b->win_off_x && a->win_off_y == b->win_off_y;
}

static void (*g_overlay)(void);
void hwpvr_set_overlay(void (*draw)(void)) { g_overlay = draw; }

static void font_capture(void);
bool hwpvr_init(void)
{
    pvr_init_params_t p;
    font_capture();
    memset(&p, 0, sizeof p);
    p.opb_sizes[PVR_LIST_OP_POLY] = PVR_BINSIZE_16;
    p.opb_sizes[PVR_LIST_OP_MOD] = PVR_BINSIZE_0;
    p.opb_sizes[PVR_LIST_TR_POLY] = PVR_BINSIZE_16;
    p.opb_sizes[PVR_LIST_TR_MOD] = PVR_BINSIZE_0;
    p.opb_sizes[PVR_LIST_PT_POLY] = PVR_BINSIZE_16;
    p.vertex_buf_size = 640 * 1024;
    p.dma_enabled = 0;
    p.fsaa_enabled = 0;
    p.autosort_disabled = 1;
    p.opb_overflow_count = 3;   /* vraie console : sans cette reserve, les triangles en trop dans une tuile de 32x32 disparaissent (Flycast ne le montre pas) */
    if (pvr_init(&p) != 0) return false;
    pvr_set_bg_color(0.0f, 0.0f, 0.0f);
    g_fb_tex = pvr_mem_malloc(FB_TEX_W * FB_TEX_H * 2u);
    g_txt_tex = pvr_mem_malloc(512u * 128u * 2u);
    if (!g_fb_tex || !g_txt_tex) return false;
    return true;
}

static void slot_free(TexSlot *s);

/* Nouveau jeu : oublie les textures et les listes du precedent. */
void hwpvr_attach(PsxMachine *m)
{
    pvr_wait_ready();
    for (unsigned i = 0; i < TEX_SLOTS; ++i) if (g_slot[i].used) slot_free(&g_slot[i]);
    memset(g_slot, 0, sizeof g_slot);
    memset(g_hash, 0, sizeof g_hash);
    psx_gpu_hw_init(&g_hw);
    m->gpu.hw = &g_hw;
}

static unsigned key_hash(const PsxHwTexKey *k)
{
    return (k->clut * 0x9e5u + (k->page_x >> 6u) * 0x35u + (k->page_y >> 8u) * 0x211u + k->depth * 0x10fu + k->win_off_x * 7u + k->win_off_y * 0x4du) & (TEX_HASH - 1u);
}

static void slot_free(TexSlot *s)
{
    const int16_t n = (int16_t)(s - g_slot + 1);
    int16_t *p = &g_hash[key_hash(&s->key)];
    while (*p != 0 && *p != n) p = &g_slot[*p - 1].next;
    if (*p == n) *p = s->next;
    if (s->mem) pvr_mem_free(s->mem);
    s->mem = NULL; s->used = false;
}

/* Memoire video pour une texture : libere les plus anciennes si besoin (jamais celles de l'image en cours). */
static pvr_ptr_t tex_alloc(size_t size)
{
    for (;;) {
        pvr_ptr_t mem = pvr_mem_malloc(size);
        TexSlot *old = NULL;
        if (mem) return mem;
        for (unsigned i = 0; i < TEX_SLOTS; ++i) {
            TexSlot *s = &g_slot[i];
            if (s->used && s->frame + 1u < g_frame && (!old || s->frame < old->frame)) old = s;
        }
        if (!old) return NULL;
        slot_free(old);
    }
}

static void slot_load(PsxMachine *m, TexSlot *s)
{
    psx_gpu_hw_decode_texture(&m->gpu, &s->key, s->u0, s->v0, s->w, s->h, g_decode, &s->alpha, &s->semi);
    pvr_txr_load(g_decode, s->mem, (size_t)s->w * s->h * 2u);
}

/* Renvoie le slot de texture (charge/recharge si besoin), ou NULL si la memoire video est pleine pour cette image. */
/* hold : l'image vient d'avant, garder les texels deja charges meme si le jeu les a remplaces depuis (la console, elle, garde les pixels). */
static TexSlot *get_tex(PsxMachine *m, const PsxHwTexKey *key, const PsxHwTexBox *box, bool hold)
{
    const unsigned h0 = key_hash(key);
    unsigned u0 = box->u0 & ~15u, v0 = box->v0 & ~7u, w = 16u, h = 8u;
    uint32_t ver;
    TexSlot *s = NULL, *lru = NULL;
    for (int16_t i = g_hash[h0]; i != 0; i = g_slot[i - 1].next) {
        s = &g_slot[i - 1];
        if (!key_eq(&s->key, key)) continue;
        if (box->u0 >= s->u0 && box->v0 >= s->v0 && box->u1 <= s->u0 + s->w && box->v1 <= s->v0 + s->h) {
            ver = hold ? s->version : psx_gpu_hw_tex_version(&m->gpu, key, s->u0, s->v0, s->w, s->h);
            if (ver != s->version) { slot_load(m, s); s->version = ver; }
            s->frame = g_frame;
            return s;
        }
        /* la partie utile a grandi : la prochaine version couvre l'ancienne et la nouvelle */
        {
            const unsigned eu = s->u0 + s->w, ev = s->v0 + s->h;
            if (s->u0 < u0) u0 = s->u0;
            if (s->v0 < v0) v0 = s->v0;
            while (w < box->u1 - u0 || w < eu - u0) w *= 2u;
            while (h < box->v1 - v0 || h < ev - v0) h *= 2u;
        }
        slot_free(s);
        break;
    }
    while (w < box->u1 - u0) w *= 2u;
    while (h < box->v1 - v0) h *= 2u;
    if (w >= 256u) { w = 256u; u0 = 0u; } else if (u0 + w > 256u) u0 = 256u - w;
    if (h >= 256u) { h = 256u; v0 = 0u; } else if (v0 + h > 256u) v0 = 256u - h;
    s = NULL;
    for (unsigned i = 0; i < TEX_SLOTS && !s; ++i) {
        if (!g_slot[i].used) s = &g_slot[i];
        else if (g_slot[i].frame != g_frame && (!lru || g_slot[i].frame < lru->frame)) lru = &g_slot[i];
    }
    if (!s) { if (!lru) return NULL; slot_free(lru); s = lru; }
    s->mem = tex_alloc((size_t)w * h * 2u);
    if (!s->mem) return NULL;
    s->used = true; s->key = *key; s->frame = g_frame;
    s->u0 = (uint16_t)u0; s->v0 = (uint16_t)v0; s->w = (uint16_t)w; s->h = (uint16_t)h;
    s->hdr_for = 0u;
    s->ku = 1.0f / (float)w; s->kv = 1.0f / (float)h;
    s->version = psx_gpu_hw_tex_version(&m->gpu, key, u0, v0, w, h);
    s->next = g_hash[h0]; g_hash[h0] = (int16_t)(s - g_slot + 1);
    slot_load(m, s);
    return s;
}

static inline uint32_t pack_argb(unsigned a, unsigned r, unsigned g, unsigned b)
{
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static unsigned g_fb_w = 512u, g_fb_h = 256u, g_fb_uw = 320u, g_fb_uh = 240u;
static void draw_quad(int list_id, pvr_ptr_t tex, int fmt, int tw, int th, float x0, float y0, float x1, float y1,
                      float u1, float v1, float z, bool alpha);

/* Passe de dessin d'une liste PVR. pass : 0 = OP, 1 = PT, 2 = TR. */
/* Primitives de la liste, triees par liste PowerVR : opaques, a pixels transparents, semi-transparentes (l'ordre de dessin est garde). */
static uint16_t g_order[3][PSX_HW_MAX_TRIS];
static unsigned g_norder[3];

static void sort_prims(const PsxHwList *l, TexSlot *const *slot_of)
{
    /* selon la texture : liste d'une primitive ordinaire, liste d'une primitive semi-transparente */
    static uint8_t plain[PSX_HW_MAX_TEX + 1u], semi[PSX_HW_MAX_TEX + 1u];
    plain[0] = 0u; semi[0] = 2u;
    for (unsigned i = 0u; i < l->ntex; ++i) {
        const TexSlot *const s = slot_of[i];
        plain[i + 1u] = s && s->alpha ? 1u : 0u;
        semi[i + 1u] = !s || s->semi ? 2u : plain[i + 1u];
    }
    g_norder[0] = g_norder[1] = g_norder[2] = 0u;
    for (unsigned i = 0u; i < l->count; ++i) {
        const PsxHwTri *const t = &l->tri[i];
        const unsigned p = t->blend ? semi[t->tex] : plain[t->tex];
        g_order[p][g_norder[p]++] = (uint16_t)i;
    }
}

static void prim_header(pvr_poly_hdr_t *hdr, int list_id, const TexSlot *s, unsigned blend)
{
    pvr_poly_cxt_t cxt;
    if (s) pvr_poly_cxt_txr(&cxt, list_id, PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_NONTWIDDLED, s->w, s->h, s->mem, PVR_FILTER_NONE);
    else pvr_poly_cxt_col(&cxt, list_id);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_GREATER;
    cxt.depth.write = PVR_DEPTHWRITE_ENABLE;
    if (s) { cxt.txr.env = PVR_TXRENV_MODULATEALPHA; cxt.txr.alpha = PVR_TXRALPHA_ENABLE; }
    if (list_id == PVR_LIST_TR_POLY) {
        cxt.gen.alpha = PVR_ALPHA_ENABLE;
        switch (blend) {
        case 1: cxt.blend.src = PVR_BLEND_SRCALPHA; cxt.blend.dst = PVR_BLEND_INVSRCALPHA; break;
        case 2: cxt.blend.src = PVR_BLEND_ONE; cxt.blend.dst = PVR_BLEND_ONE; break;
        case 3: cxt.blend.src = PVR_BLEND_ZERO; cxt.blend.dst = PVR_BLEND_INVDESTCOLOR; break;
        default: cxt.blend.src = PVR_BLEND_SRCALPHA; cxt.blend.dst = PVR_BLEND_ONE; break;
        }
    }
    pvr_poly_compile(hdr, &cxt);
}

static void draw_pass(const PsxHwList *l, TexSlot *const *slot_of, unsigned pass, float ox, float oy, float sx, float sy)
{
    const int list_id = pass == 0 ? PVR_LIST_OP_POLY : (pass == 1 ? PVR_LIST_PT_POLY : PVR_LIST_TR_POLY);
    const unsigned count = l ? g_norder[pass] : 0u;
    int last_tex = -2, last_blend = -2;
    float u0 = 0.0f, v0 = 0.0f, ku = 0.0f, kv = 0.0f;
    uint32_t alpha = 0xff000000u;
    TexSlot *s = NULL;
    ox *= -sx; oy *= -sy;
    pvr_list_begin(list_id);
    if (pass == 0u && (!l || l->vram_bg)) {
        draw_quad(list_id, g_fb_tex, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED, (int)g_fb_w, (int)g_fb_h, 0.0f, 0.0f, 640.0f, 480.0f,
                  (float)g_fb_uw / (float)g_fb_w, (float)g_fb_uh / (float)g_fb_h, 0.0005f, false);
    }
    for (unsigned o = 0u; o < count; ++o) {
        const unsigned i = g_order[pass][o];
        const PsxHwTri *const t = &l->tri[i];
        const unsigned blend = pass == 2u ? t->blend : 0u;
        const float z = 0.001f + (float)i * 1e-5f;
        if (o + 1u < count) __builtin_prefetch(&l->tri[g_order[pass][o + 1u]]);
        if ((int)t->tex != last_tex || (int)blend != last_blend) {
            static pvr_poly_hdr_t flat[5];
            static bool flat_ready[5];
            s = t->tex ? slot_of[t->tex - 1u] : NULL;
            if (s) {
                if (s->hdr_for != blend + 1u || s->hdr_pass != pass) { prim_header(&s->hdr, list_id, s, blend); s->hdr_for = (uint8_t)(blend + 1u); s->hdr_pass = (uint8_t)pass; }
                pvr_prim(&s->hdr, sizeof s->hdr);
                u0 = -(float)s->u0 * s->ku; v0 = -(float)s->v0 * s->kv; ku = s->ku; kv = s->kv;
            } else {
                if (!flat_ready[blend]) { prim_header(&flat[blend], list_id, NULL, blend); flat_ready[blend] = true; }
                pvr_prim(&flat[blend], sizeof flat[0]);
                u0 = v0 = ku = kv = 0.0f;
            }
            alpha = blend == 1u ? 0x80000000u : (blend == 4u ? 0x40000000u : 0xff000000u);
            last_tex = t->tex; last_blend = (int)blend;
        }
        {
            const int last = t->n - 1;
            if (!s) for (int k = 0; k <= last; ++k) {         /* sans texture */
                const PsxHwVertex *const p = &t->v[k];
                pvr_vertex_t *const v = pvr_dr_target();
                const uint32_t c = *(const uint32_t __attribute__((may_alias)) *)(const void *)&p->r;
                v->flags = k == last ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
                v->x = p->x * sx + ox;
                v->y = p->y * sy + oy;
                v->z = z;
                v->argb = alpha | (c & 0x0000ff00u) | ((c & 0xffu) << 16u) | ((c >> 16u) & 0xffu);
                pvr_dr_commit(v);
            } else for (int k = 0; k <= last; ++k) {          /* ecrit directement dans la file d'attente du SH4 */
                const PsxHwVertex *const p = &t->v[k];
                pvr_vertex_t *const v = pvr_dr_target();
                uint32_t c = *(const uint32_t __attribute__((may_alias)) *)(const void *)&p->r;          /* 00BBGGRR */
                { const uint32_t high = (c >> 7u) & 0x00010101u; c = ((c & 0x007f7f7fu) << 1u) | (high * 255u); }     /* x2, plafonne a 255 */
                v->flags = k == last ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
                v->x = p->x * sx + ox;
                v->y = p->y * sy + oy;
                v->z = z;
                v->u = p->u * ku + u0;
                v->v = p->v * kv + v0;
                v->argb = alpha | (c & 0x0000ff00u) | ((c & 0xffu) << 16u) | ((c >> 16u) & 0xffu);
                v->oargb = 0u;
                pvr_dr_commit(v);
            }
        }
    }
    if (pass == 1u && g_txt_ready)
        draw_quad(list_id, g_txt_tex, PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_NONTWIDDLED, 512, 128, 8.0f, 8.0f, 520.0f, 136.0f, 1.0f, 1.0f, 0.9f, true);
    if (pass == 2u && g_overlay) g_overlay();
    pvr_list_finish();
}

static void draw_quad(int list_id, pvr_ptr_t tex, int fmt, int tw, int th, float x0, float y0, float x1, float y1,
                      float u1, float v1, float z, bool alpha)
{
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    pvr_vertex_t v;
    pvr_poly_cxt_txr(&cxt, list_id, fmt, tw, th, tex, PVR_FILTER_NONE);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_GREATER;
    cxt.depth.write = PVR_DEPTHWRITE_ENABLE;
    if (alpha) { cxt.txr.alpha = PVR_TXRALPHA_ENABLE; cxt.txr.env = PVR_TXRENV_MODULATEALPHA; }
    pvr_poly_compile(&hdr, &cxt);
    pvr_prim(&hdr, sizeof hdr);
    memset(&v, 0, sizeof v);
    v.argb = 0xffffffffu; v.z = z;
    v.flags = PVR_CMD_VERTEX;
    v.x = x0; v.y = y0; v.u = 0.0f; v.v = 0.0f; pvr_prim(&v, sizeof v);
    v.x = x1; v.y = y0; v.u = u1;   v.v = 0.0f; pvr_prim(&v, sizeof v);
    v.x = x0; v.y = y1; v.u = 0.0f; v.v = v1;   pvr_prim(&v, sizeof v);
    v.flags = PVR_CMD_VERTEX_EOL;
    v.x = x1; v.y = y1; v.u = u1;   v.v = v1;   pvr_prim(&v, sizeof v);
}

/* Police du BIOS (12x24), copiee au demarrage : pendant une lecture du disque en flux, le vrai BIOS la garde verrouillee (elle partage le bus du
 * lecteur) et bfont_draw attendrait sans fin. */
#define FONT_W 12u
#define FONT_H 24u
static uint16_t g_font[95][FONT_H];

static void font_capture(void)
{
    static uint16_t cell[FONT_W * FONT_H];
    bfont_set_foreground_color(0xffffffffu);
    bfont_set_background_color(0x00000000u);
    for (unsigned c = 0u; c < 95u; ++c) {
        const char s[2] = { (char)(c + 32u), 0 };
        memset(cell, 0, sizeof cell);
        bfont_draw_str(cell, FONT_W, 1, s);
        for (unsigned y = 0u; y < FONT_H; ++y) {
            unsigned bits = 0u;
            for (unsigned x = 0u; x < FONT_W; ++x) bits |= (cell[y * FONT_W + x] ? 1u : 0u) << x;
            g_font[c][y] = (uint16_t)bits;
        }
    }
}

static void font_draw(uint16_t *to, unsigned pitch, const char *s)
{
    for (unsigned column = 0u; *s && (column + 1u) * FONT_W <= pitch; ++s, ++column) {
        const unsigned c = (uint8_t)*s - 32u;
        if (c >= 95u) continue;
        for (unsigned y = 0u; y < FONT_H; ++y) {
            uint16_t *const d = to + y * pitch + column * FONT_W;
            for (unsigned x = 0u, bits = g_font[c][y]; bits; ++x, bits >>= 1) if (bits & 1u) d[x] = 0xffffu;      /* ARGB1555 opaque */
        }
    }
}

static void update_text(const char *l0, const char *l1, const char *l2, const char *l3)
{
    const char *ln[4] = { l0, l1, l2, l3 };
    bool changed = !g_txt_ready;
    for (int i = 0; i < 4; ++i) if (strncmp(g_txt_prev[i], ln[i], sizeof g_txt_prev[i]) != 0) changed = true;
    if (!changed) return;
    memset(g_txt_buf, 0, sizeof g_txt_buf);
    for (int i = 0; i < 4; ++i) {
        strncpy(g_txt_prev[i], ln[i], sizeof g_txt_prev[i] - 1u);
        g_txt_prev[i][sizeof g_txt_prev[i] - 1u] = 0;
        font_draw(g_txt_buf + (unsigned)i * 30u * 512u, 512u, ln[i]);
    }
    pvr_txr_load(g_txt_buf, g_txt_tex, sizeof g_txt_buf);
    g_txt_ready = true;
}

/* Numero de la derniere image complete du jeu (change quand il y a du nouveau a montrer). */
void hwpvr_allow_skip(bool on) { g_hw.allow_skip = on; }
uint32_t hwpvr_serial(void) { return g_hw.shown_serial; }

bool hwpvr_present(PsxMachine *m, const char *l0, const char *l1, const char *l2, const char *l3)
{
    PsxGpuDisplayModeInfo mi;
    unsigned w = 320u, h = 240u;
    const PsxHwList *l;
    static TexSlot *slot_of[PSX_HW_MAX_TEX];
    static unsigned beat = 640u;
    if (psx_gpu_get_display_mode_info(&m->gpu, &mi) && mi.width && mi.height) { w = mi.width; h = mi.height; }
    if (w > 640u) w = 640u;
    if (h > 480u) h = 480u;
    ++g_frame;
    l = psx_gpu_hw_shown(&g_hw);
    update_text(l0, l1, l2, l3);

    pvr_wait_ready();
    if (l) {
        static uint32_t last_serial;
        const bool again = g_hw.shown_serial == last_serial;            /* meme image qu'au dernier passage */
        last_serial = g_hw.shown_serial;
        for (unsigned i = 0; i < l->ntex; ++i) slot_of[i] = get_tex(m, &l->tex[i], &l->box[i], again || l->frozen[i]);
    }
    if (!l || l->vram_bg) {
        g_fb_w = w <= 512u ? 512u : 1024u;
        g_fb_h = h <= 256u ? 256u : 512u;
        g_fb_uw = w; g_fb_uh = h;
        if (!psx_gpu_scanout_rgb565(&m->gpu, w, h, g_fb_stage, g_fb_w)) memset(g_fb_stage, 0, g_fb_w * h * 2u);
        pvr_txr_load(g_fb_stage, g_fb_tex, g_fb_w * h * 2u);
    }
    {
        const float ox = l ? (float)l->disp_x : 0.0f, oy = l ? (float)l->disp_y : 0.0f;
        const float sx = 640.0f / (float)w, sy = 480.0f / (float)h;
        pvr_scene_begin();
        if (l) sort_prims(l, slot_of);
        draw_pass(l, slot_of, 0u, ox, oy, sx, sy);
        draw_pass(l, slot_of, 1u, ox, oy, sx, sy);
        draw_pass(l, slot_of, 2u, ox, oy, sx, sy);
        pvr_scene_finish();
    }
    (void)beat;
    return true;
}
