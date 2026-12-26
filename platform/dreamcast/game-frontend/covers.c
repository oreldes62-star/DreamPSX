/* Jaquettes du menu. Pour chaque jeu, dans l'ordre : une image fournie par le joueur a cote du jeu (meme nom, en .jpg, .png ou .bmp, ou « cover » dans son
 * dossier), une illustration originale livree avec DreamPSX, sinon un disque teinte selon le nom. */
#include <kos.h>
#include <dc/pvr.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "covers.h"
#include "covers_data.h"

/* Memoire de travail : les grands tampons de l'emulateur, inutilises tant qu'aucun jeu ne tourne. Tout est oublie apres chaque image. */
#define POOLS_MAX 6u
static struct { uint8_t *base; size_t size, used; } g_pool[POOLS_MAX];
static unsigned g_pools;
void covers_add_memory(void *base, size_t size) { if (g_pools < POOLS_MAX) { g_pool[g_pools].base = base; g_pool[g_pools].size = size; ++g_pools; } }
static void pool_reset(void) { for (unsigned i = 0; i < g_pools; ++i) g_pool[i].used = 0u; }

static void *pool_alloc(size_t n)                    /* dans le plus petit tampon ou cela tient */
{
    int best = -1;
    n = (n + 63u) & ~(size_t)31u;                    /* 32 octets devant : la taille */
    for (unsigned i = 0; i < g_pools; ++i)
        if (g_pool[i].size - g_pool[i].used >= n && (best < 0 || g_pool[i].size < g_pool[best].size)) best = (int)i;
    if (best < 0) return NULL;
    uint8_t *const p = g_pool[best].base + g_pool[best].used;
    g_pool[best].used += n;
    *(size_t *)p = n;
    return p + 32;
}
static void pool_free(void *q)                       /* rend seulement le dernier morceau d'un tampon */
{
    if (!q) return;
    uint8_t *const p = (uint8_t *)q - 32;
    for (unsigned i = 0; i < g_pools; ++i)
        if (p >= g_pool[i].base && p < g_pool[i].base + g_pool[i].size && p + *(size_t *)p == g_pool[i].base + g_pool[i].used) g_pool[i].used = (size_t)(p - g_pool[i].base);
}
static void *pool_resize(void *q, size_t old, size_t n)
{
    void *const r = pool_alloc(n);
    if (r && q) { memcpy(r, q, old < n ? old : n); pool_free(q); }
    return r;
}

#define STBI_MALLOC(n) pool_alloc(n)
#define STBI_FREE(p) pool_free(p)
#define STBI_REALLOC_SIZED(p, a, b) pool_resize(p, a, b)
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 2048
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../../third_party/stb/stb_image.h"
#pragma GCC diagnostic pop

#define TEX_SIZE 256u
static uint16_t g_pixels[COVER_SIZE * COVER_SIZE] __attribute__((aligned(32)));
static pvr_ptr_t g_tex;
static pvr_poly_hdr_t g_hdr;
static bool g_ready;
static float g_w, g_h;
static uint32_t g_tint;
static uint64_t g_since;                             /* apparition en fondu */

bool covers_open(void)
{
    pvr_poly_cxt_t cxt;
    g_ready = false;
    if (!g_tex) g_tex = pvr_mem_malloc(TEX_SIZE * TEX_SIZE * 2u);
    if (!g_tex) return false;
    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED, TEX_SIZE, TEX_SIZE, g_tex, PVR_FILTER_BILINEAR);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_GEQUAL;
    pvr_poly_compile(&g_hdr, &cxt);
    return true;
}
void covers_close(void)                              /* la memoire video sert aux jeux */
{
    if (!g_tex) return;
    pvr_wait_render_done();
    pvr_mem_free(g_tex);
    g_tex = NULL; g_ready = false;
}

/* Reduit (moyenne des pixels recouverts) pour tenir dans COVER_SIZE, proportions gardees, puis envoie au PowerVR. */
static bool show(const uint8_t *file, size_t size)
{
    int w, h, n;
    unsigned dw, dh;
    uint8_t *const rgb = stbi_load_from_memory(file, (int)size, &w, &h, &n, 3);
    if (!rgb || w < 1 || h < 1) return false;
    dw = w >= h ? COVER_SIZE : COVER_SIZE * (unsigned)w / (unsigned)h;
    dh = h >= w ? COVER_SIZE : COVER_SIZE * (unsigned)h / (unsigned)w;
    if (!dw) dw = 1u;
    if (!dh) dh = 1u;
    pvr_wait_render_done();
    for (unsigned y = 0; y < dh; ++y) {
        const unsigned y0 = y * (unsigned)h / dh, y1e = (y + 1u) * (unsigned)h / dh, y1 = y1e > y0 ? y1e : y0 + 1u;
        uint16_t *const line = g_pixels;
        for (unsigned x = 0; x < dw; ++x) {
            const unsigned x0 = x * (unsigned)w / dw, x1e = (x + 1u) * (unsigned)w / dw, x1 = x1e > x0 ? x1e : x0 + 1u;
            uint32_t r = 0u, g = 0u, b = 0u;
            for (unsigned v = y0; v < y1; ++v) for (const uint8_t *p = rgb + (v * (unsigned)w + x0) * 3u, *const e = p + (x1 - x0) * 3u; p < e; p += 3) { r += p[0]; g += p[1]; b += p[2]; }
            const uint32_t k = (x1 - x0) * (y1 - y0);
            const uint32_t d = ((x ^ y) & 1u) ? 4u : 0u;                     /* tramage leger : 5 bits par couleur montrent des bandes */
            r = r / k + d; g = g / k + d / 2u; b = b / k + d;
            line[x] = (uint16_t)((r > 255u ? 31u : r >> 3) << 11 | (g > 255u ? 63u : g >> 2) << 5 | (b > 255u ? 31u : b >> 3));
        }
        if (dw < COVER_SIZE) line[dw] = line[dw - 1u];
        pvr_txr_load(line, (uint8_t *)g_tex + y * TEX_SIZE * 2u, ((dw + 16u) & ~15u) * 2u);
        if (y + 1u == dh) pvr_txr_load(line, (uint8_t *)g_tex + dh * TEX_SIZE * 2u, ((dw + 16u) & ~15u) * 2u);
    }
    g_w = (float)dw; g_h = (float)dh;
    return true;
}

static bool show_file(const char *path)
{
    uint32_t size = 0u;
    void *const h = storage_io.open(NULL, path, &size);
    uint8_t *data;
    bool ok;
    if (!h) return false;
    pool_reset();
    data = size <= 2u * 1024u * 1024u ? pool_alloc(size + 32u) : NULL;
    ok = data && storage_io.read(NULL, h, 0u, data, size);
    storage_io.close(NULL, h);
    return ok && show(data, size);
}

static bool has(const char *text, const char *word)
{
    const size_t n = strlen(word);
    for (; *text; ++text) if (strncasecmp(text, word, n) == 0) return true;
    return false;
}

void covers_select(const GameEntry *e)
{
    static const char *const ext[] = { "jpg", "png", "jpeg", "bmp" };
    char path[PSX_GAME_PATH_MAX + 8u];
    const uint8_t *data = cover_disc;
    size_t size = sizeof cover_disc;
    if (!g_tex) return;
    g_ready = false; g_tint = 0xffffffu;
    for (unsigned pass = 0; pass < 2u; ++pass) {
        const char *const slash = strrchr(e->path, '/');
        const char *const dot = strrchr(e->path, '.');
        const unsigned dirlen = slash ? (unsigned)(slash - e->path) : 0u;
        if (pass == 1u && dirlen < 5u) break;        /* « cover.jpg » : dans le dossier du jeu, pas a la racine */
        for (unsigned i = 0; i < 4u && !g_ready; ++i) {
            if (pass == 0u) snprintf(path, sizeof path, "%.*s.%s", dot ? (int)(dot - e->path) : (int)strlen(e->path), e->path, ext[i]);
            else snprintf(path, sizeof path, "%.*s/cover.%s", (int)dirlen, e->path, ext[i]);
            g_ready = show_file(path);
        }
    }
    if (!g_ready) {
        if (has(e->title, "crash") && (has(e->title, "2") || has(e->title, "cortex"))) { data = cover_jungle; size = sizeof cover_jungle; }
        else if (has(e->title, "tekken")) { data = cover_dojo; size = sizeof cover_dojo; }
        else if (has(e->title, "tomb") && has(e->title, "raider")) { data = cover_cave; size = sizeof cover_cave; }
        else {
            static const uint32_t tints[] = { 0xf0a070u, 0x80b8f0u, 0x90d8a0u, 0xe898c0u, 0xe8d078u, 0xb0a0f0u, 0x78d0d0u, 0xf09090u };
            uint32_t h = 2166136261u;
            for (const char *p = e->title; *p; ++p) h = (h ^ (uint8_t)*p) * 16777619u;
            g_tint = tints[(h >> 13) & 7u];
        }
        pool_reset();
        g_ready = show(data, size);
    }
    g_since = timer_ms_gettime64();
}
void covers_forget(void) { g_ready = false; }

bool covers_draw(float x, float y)
{
    pvr_vertex_t v;
    float a = (float)(timer_ms_gettime64() - g_since) / 180.0f;
    if (!g_tex || !g_ready) return false;
    if (a > 1.0f) a = 1.0f;
    x += (float)(int)((COVER_SIZE - g_w) / 2.0f); y += (float)(int)((COVER_SIZE - g_h) / 2.0f);
    pvr_prim(&g_hdr, sizeof g_hdr);
    memset(&v, 0, sizeof v);
    v.flags = PVR_CMD_VERTEX; v.z = 2.0f; v.argb = (uint32_t)(a * 255.0f) << 24 | g_tint;
    v.x = x; v.y = y; pvr_prim(&v, sizeof v);
    v.x = x + g_w; v.u = g_w / TEX_SIZE; pvr_prim(&v, sizeof v);
    v.x = x; v.y = y + g_h; v.u = 0.0f; v.v = g_h / TEX_SIZE; pvr_prim(&v, sizeof v);
    v.flags = PVR_CMD_VERTEX_EOL; v.x = x + g_w; v.u = g_w / TEX_SIZE; pvr_prim(&v, sizeof v);
    return true;
}
