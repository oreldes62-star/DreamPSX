/* Variantes des commandes GP0 et capture des polygones par tampon d'image (rendu PowerVR). */
#include "dreampsx/gpu_hw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxGpu gpu;
static PsxGpuHw hw;

static void gp0(uint32_t w) { assert(psx_gpu_gp0_write(&gpu, w)); }
static uint32_t at(unsigned x, unsigned y) { return x | (y << 16u); }

static void start(bool capture)
{
    memset(vram, 0, sizeof vram);
    assert(psx_gpu_init(&gpu, vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    if (capture) { psx_gpu_hw_init(&hw); gpu.hw = &hw; }
    assert(psx_gpu_gp1_write(&gpu, 0x08000001u));           /* 320x240 */
    assert(psx_gpu_gp1_write(&gpu, 0x07040010u));           /* lignes 16 a 256 */
    gp0(0xe3000000u); gp0(0xe4000000u | 1023u | (511u << 10u)); gp0(0xe5000000u);
}

static void area(unsigned x0, unsigned y0, unsigned x1, unsigned y1)
{
    gp0(0xe3000000u | x0 | (y0 << 10u)); gp0(0xe4000000u | x1 | (y1 << 10u)); gp0(0xe5000000u | x0 | (y0 << 11u));
}

static void triangle(uint32_t color) { gp0(0x20000000u | color); gp0(at(0, 0)); gp0(at(40, 0)); gp0(at(0, 40)); }

static void frame(void) { psx_gpu_hw_scanline(&gpu, false); psx_gpu_hw_scanline(&gpu, true); }

int main(void)
{
    /* Nombre de mots de chaque variante : le rectangle temoin qui suit doit rester a sa place. */
    static const struct { uint8_t op, words; } forms[] = {
        { 0x20, 3 }, { 0x21, 3 }, { 0x22, 3 }, { 0x23, 3 }, { 0x25, 6 }, { 0x29, 4 }, { 0x2b, 4 }, { 0x31, 5 }, { 0x33, 5 }, { 0x39, 7 },
        { 0x40, 2 }, { 0x42, 2 }, { 0x47, 2 }, { 0x52, 3 }, { 0x57, 3 }, { 0x61, 2 }, { 0x62, 2 }, { 0x63, 2 }, { 0x67, 3 }, { 0x6a, 1 },
        { 0x6b, 1 }, { 0x6c, 2 }, { 0x6f, 2 }, { 0x72, 1 }, { 0x73, 1 }, { 0x7a, 1 }, { 0x7b, 1 }, { 0x81, 3 }, { 0x9f, 3 },
    };
    for (unsigned i = 0u; i < sizeof forms / sizeof forms[0]; ++i) {
        start(false);
        gp0((uint32_t)forms[i].op << 24u);
        for (unsigned w = 0u; w < forms[i].words; ++w) gp0(0x00010001u);
        gp0(0x600000ffu); gp0(at(600, 300)); gp0(at(4, 4));
        assert(vram[300u * 1024u + 600u] == 0x001fu);
    }

    /* Deux tampons, zone de dessin plus petite que l'ecran : l'image du tampon affiche est trouvee. */
    start(true);
    for (unsigned n = 0u; n < 6u; ++n) {
        const unsigned draw = (n & 1u) ? 0u : 320u;
        const PsxHwList *l;
        assert(psx_gpu_gp1_write(&gpu, 0x05000000u | (320u - draw)));
        area(draw, 12u, draw + 319u, 227u);
        gp0(0x02000000u); gp0(at(draw, 0)); gp0(at(320, 240));
        triangle(0x0000ffu);
        assert(psx_gpu_gp1_write(&gpu, 0x05000000u | draw));
        frame();
        l = psx_gpu_hw_shown(&hw);
        assert(l && l->disp_x == (int)draw && l->count == 2u && !l->vram_bg);          /* fond + triangle */
        assert(l->tri[0].n == 4u && l->tri[1].n == 3u && l->tri[1].v[0].x == (float)draw && l->tri[1].v[0].y == 12.0f);
    }

    /* Hors ecran : c'est une texture calculee par le jeu, dessinee pour de vrai dans la VRAM. */
    area(700u, 256u, 763u, 319u);
    triangle(0x00ff00u);
    assert(vram[260u * 1024u + 704u] == 0x03e0u);

    /* Seule la partie utile d'une texture compte ; sans texel semi-transparent, le triangle est opaque. */
    {
        const PsxHwTexKey k = { 640u, 256u, 0u, 2u, 0u, 0u, 0u, 0u };
        static uint16_t out[16u * 8u];
        bool alpha = false, semi = true;
        uint32_t v;
        for (unsigned i = 0u; i < 16u; ++i) vram[264u * 1024u + 656u + i] = 0x001fu;
        v = psx_gpu_hw_tex_version(&gpu, &k, 16u, 8u, 16u, 8u);
        psx_gpu_hw_decode_texture(&gpu, &k, 16u, 8u, 16u, 8u, out, &alpha, &semi);
        assert(out[0] == 0xfc00u && out[16] == 0u && alpha && !semi);
        psx_gpu_hw_texture_dirty(&gpu, 900u, 256u, 8u, 8u);
        assert(v == psx_gpu_hw_tex_version(&gpu, &k, 16u, 8u, 16u, 8u));
        psx_gpu_hw_texture_dirty(&gpu, 660u, 270u, 8u, 8u);
        assert(v != psx_gpu_hw_tex_version(&gpu, &k, 16u, 8u, 16u, 8u));
    }
    puts("capture GPU : OK");
    return 0;
}
