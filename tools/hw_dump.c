#include "stdio_game_io.h"
/* Banc de verification du rendu materiel : execute le BIOS avec la capture de polygones, rasterise la liste avec un
 * rasteriseur de reference tres simple et ecrit une image PPM (affichage sans/avec rendu materiel). */
#include "dreampsx/machine.h"
#include "dreampsx/fast_cpu.h"
#include "dreampsx/gpu_hw.h"
#include "dreampsx/memcard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static uint8_t ram[PSX_RAM_SIZE] __attribute__((aligned(32)));
static uint8_t bios[PSX_BIOS_SIZE] __attribute__((aligned(32)));
static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine m;
static PsxGpuHw hw;
static uint8_t img[640 * 480 * 3];

static void put(int x, int y, int r, int g, int b, int blend)
{
    uint8_t *p;
    if (x < 0 || y < 0 || x >= 640 || y >= 480) return;
    p = &img[(y * 640 + x) * 3];
    if (blend == 1) { p[0] = (uint8_t)((p[0] + r) / 2); p[1] = (uint8_t)((p[1] + g) / 2); p[2] = (uint8_t)((p[2] + b) / 2); }
    else if (blend == 2) { int v; v = p[0] + r; p[0] = v > 255 ? 255 : v; v = p[1] + g; p[1] = v > 255 ? 255 : v; v = p[2] + b; p[2] = v > 255 ? 255 : v; }
    else if (blend == 3) { int v; v = p[0] - r; p[0] = v < 0 ? 0 : v; v = p[1] - g; p[1] = v < 0 ? 0 : v; v = p[2] - b; p[2] = v < 0 ? 0 : v; }
    else if (blend == 4) { int v; v = p[0] + r / 4; p[0] = v > 255 ? 255 : v; v = p[1] + g / 4; p[1] = v > 255 ? 255 : v; v = p[2] + b / 4; p[2] = v > 255 ? 255 : v; }
    else { p[0] = (uint8_t)r; p[1] = (uint8_t)g; p[2] = (uint8_t)b; }
}

static FILE *g_bin;
static bool rd(void *x, size_t off, void *d, size_t n) { (void)x; return !fseek(g_bin, (long)off, SEEK_SET) && fread(d, 1, n, g_bin) == n; }

/* Ecrit l'image affichee (reference logicielle ou liste de triangles). */
static void shot(const char *out, int use_hw)
{
    {
        PsxGpuDisplayModeInfo mi;
        unsigned w = 320, h = 240;
        if (psx_gpu_get_display_mode_info(&m.gpu, &mi) && mi.width && mi.height) { w = mi.width; h = mi.height; }
        fprintf(stderr, "affichage %ux%u debut (%u,%u)\n", w, h, m.gpu.display.start_x, m.gpu.display.start_y);
        {
            static uint16_t stage[1024 * 512];
            psx_gpu_scanout_rgb565(&m.gpu, w, h, stage, 1024);
            for (int y = 0; y < 480; ++y) for (int x = 0; x < 640; ++x) {
                uint16_t c = stage[(y * h / 480) * 1024 + (x * w / 640)];
                img[(y * 640 + x) * 3] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
                img[(y * 640 + x) * 3 + 1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
                img[(y * 640 + x) * 3 + 2] = (uint8_t)((c & 31) * 255 / 31);
            }
        }
        if (use_hw) {
            const PsxHwList *l = psx_gpu_hw_shown(&hw);
            unsigned long texbytes = 0;
            static uint16_t texbuf[PSX_HW_MAX_TEX][65536];
            static bool texalpha[PSX_HW_MAX_TEX], texsemi[PSX_HW_MAX_TEX];
            fprintf(stderr, "liste: %s, triangles=%u, textures=%u, perdus=%u\n", l ? "trouvee" : "AUCUNE", l ? l->count : 0, l ? l->ntex : 0, hw.dropped);
            if (l) {
                if (!l->vram_bg) memset(img, 0, sizeof img);
                const float sx = 640.0f / (float)w, sy = 480.0f / (float)h;
                for (unsigned t = 0; t < l->ntex; ++t) {
                    unsigned long tw = 16, th = 16, wu = l->box[t].u1 - (l->box[t].u0 & ~15u), wv = l->box[t].v1 - (l->box[t].v0 & ~7u);
                    while (tw < wu) tw *= 2; while (th < wv) th *= 2;
                    texbytes += tw * th * 2;
                    psx_gpu_hw_decode_texture(&m.gpu, &l->tex[t], 0, 0, 256, 256, texbuf[t], &texalpha[t], &texsemi[t]);
                }
                fprintf(stderr, "textures : %lu Kio\n", texbytes / 1024);
                for (unsigned i = 0; i < l->count; ++i) {
                    for (int part = 0; part < l->tri[i].n - 2; ++part) {
                    const PsxHwTri two = { .v = { l->tri[i].v[part], l->tri[i].v[part + 1], l->tri[i].v[part + 2] }, .tex = l->tri[i].tex, .blend = l->tri[i].blend, .n = 3 }, *t = &two;
                    float X[3], Y[3];
                    for (int k = 0; k < 3; ++k) { X[k] = (t->v[k].x - (float)l->disp_x) * sx; Y[k] = (t->v[k].y - (float)l->disp_y) * sy; }
                    {
                        const float den = (Y[1] - Y[2]) * (X[0] - X[2]) + (X[2] - X[1]) * (Y[0] - Y[2]);
                        float minx = fminf(X[0], fminf(X[1], X[2])), maxx = fmaxf(X[0], fmaxf(X[1], X[2]));
                        float miny = fminf(Y[0], fminf(Y[1], Y[2])), maxy = fmaxf(Y[0], fmaxf(Y[1], Y[2]));
                        if (fabsf(den) < 1e-6f) continue;
                        for (int y = (int)floorf(miny); y <= (int)ceilf(maxy); ++y)
                            for (int x = (int)floorf(minx); x <= (int)ceilf(maxx); ++x) {
                                const float px = (float)x + 0.5f, py = (float)y + 0.5f;
                                const float a = ((Y[1] - Y[2]) * (px - X[2]) + (X[2] - X[1]) * (py - Y[2])) / den;
                                const float b = ((Y[2] - Y[0]) * (px - X[2]) + (X[0] - X[2]) * (py - Y[2])) / den;
                                const float c = 1.0f - a - b;
                                float r, g, bl;
                                if (a < 0 || b < 0 || c < 0) continue;
                                r = a * t->v[0].r + b * t->v[1].r + c * t->v[2].r;
                                g = a * t->v[0].g + b * t->v[1].g + c * t->v[2].g;
                                bl = a * t->v[0].b + b * t->v[1].b + c * t->v[2].b;
                                if (t->tex) {
                                    const float u = a * t->v[0].u + b * t->v[1].u + c * t->v[2].u;
                                    const float v = a * t->v[0].v + b * t->v[1].v + c * t->v[2].v;
                                    const uint16_t tx = texbuf[t->tex - 1][(((int)floorf(v)) & 255) * 256 + (((int)floorf(u)) & 255)];
                                    if (!(tx & 0x8000u)) continue;
                                    r = r * (float)(((tx >> 10) & 31) * 255 / 31) / 128.0f;
                                    g = g * (float)(((tx >> 5) & 31) * 255 / 31) / 128.0f;
                                    bl = bl * (float)((tx & 31) * 255 / 31) / 128.0f;
                                    r = r > 255 ? 255 : r; g = g > 255 ? 255 : g; bl = bl > 255 ? 255 : bl;
                                }
                                put(x, y, (int)r, (int)g, (int)bl, t->tex && !texsemi[t->tex - 1] ? 0 : t->blend);
                            }
                    }
                    }
                }
            }
        }
    }
    {
        FILE *o = fopen(out, "wb");
        fprintf(o, "P6\n640 480\n255\n");
        fwrite(img, 1, sizeof img, o);
        fclose(o);
    }
}

/* PLAY="t:masque:duree,..." : boutons PS1 (hexa, 1 = appuye) a la seconde t. */
static uint16_t play_buttons(double t)
{
    const char *p = getenv("PLAY");
    unsigned b = 0u;
    while (p && *p) {
        double at = 0, len = 0; unsigned mask = 0u;
        if (sscanf(p, "%lf:%x:%lf", &at, &mask, &len) == 3 && t >= at && t < at + len) b |= mask;
        p = strchr(p, ','); if (p) ++p;
    }
    return (uint16_t)~b;
}

/* hw_dump bios.bin secondes 0|1 image.ppm [jeu.cue|bin|iso|chd]
 * variables : PLAY (manette), EVERY=n (une image toutes les n secondes : image.ppm.NNN), LITE=1, PCS=1 (echantillons du compteur ordinal),
 * POKE (memoire), RAMOUT=fichier (RAM a la fin), VRAMOUT=image de la VRAM */
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    const double secs = atof(argv[2]);
    const int use_hw = atoi(argv[3]);
    const char *out = argv[4];
    unsigned frames = (unsigned)(secs * 100);
    if (!f || fread(bios, 1, sizeof bios, f) != sizeof bios) return 1;
    fclose(f);
    psx_machine_init(&m, ram, sizeof ram, bios, sizeof bios, vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT);
    psx_machine_reset(&m);
    psx_cdrom_set_command_latency(&m.cdrom, 50000u); psx_sio0_set_ack_delay(&m.sio, 300u);
    if (argc > 5) {
        static PsxDiscImage disc; static PsxGameImage gi;
        if (!psx_game_image_open(&gi, &stdio_io, argv[5]) || !psx_disc_mount_cue_reader(&disc, gi.cue, gi.cue_size, gi.size, psx_game_image_read, &gi) || !psx_cdrom_mount_disc(&m.cdrom, &disc)) return 1;
        psx_irq_set_line(&m.irq, 2u, psx_cdrom_irq_output(&m.cdrom)); psx_machine_refresh_interrupts(&m);
    }
    m.lite = getenv("LITE") != NULL;
    if (use_hw) { psx_gpu_hw_init(&hw); m.gpu.hw = &hw; hw.allow_skip = getenv("SKIP") != NULL; }
    static uint8_t card[PSX_MEMCARD_SIZE];                 /* CARD=fichier : carte memoire brute (.mcr), creee si absente, reecrite a la fin */
    if (getenv("CARD")) {
        FILE *c = fopen(getenv("CARD"), "rb");
        if (!c || fread(card, 1, sizeof card, c) != sizeof card) psx_memcard_format(card);
        if (c) fclose(c);
        psx_sio0_insert_card(&m.sio, card);
    }
    for (unsigned i = 0; i < frames; ++i) {
        psx_sio0_set_buttons(&m.sio, play_buttons(i / 100.0));
        psx_fast_run(&m, 338688u);
        for (const char *p = getenv("POKE"); p && *p; ) {          /* POKE="instant:adresse:octets:valeur,..." : change la RAM une fois (aller droit a une scene) */
            double at; unsigned a, n; int v;
            if (sscanf(p, "%lf:%x:%u:%i", &at, &a, &n, &v) == 4 && i == (unsigned)(at * 100 + .5)) memcpy(&ram[a & 0x1fffff], &v, n);
            p = strchr(p, ','); if (p) ++p;
        }
        if (getenv("PCS") && i + 100u >= frames) printf("%08x\n", m.cpu.pc);
        if (getenv("EVERY") && (i + 1u) % (unsigned)(100 * atoi(getenv("EVERY"))) == 0u) {
            char name[512]; snprintf(name, sizeof name, "%s.%03u", out, (i + 1u) / 100u); shot(name, use_hw);
        }
        if (use_hw && getenv("HWDBG") && i % 20 == 0) {
            fprintf(stderr, "t=%u disp=(%u,%u) draw=(%u,%u) :", i, m.gpu.display.start_x, m.gpu.display.start_y, m.gpu.draw_area_left, m.gpu.draw_area_top);
            for (int k = 0; k < PSX_HW_LISTS; ++k) fprintf(stderr, " [%d used=%d ecran=%d,%d-%d,%d n=%u tex=%u fond=%d perime=%d]", k, hw.list[k]->used, hw.list[k]->left, hw.list[k]->top, hw.list[k]->right, hw.list[k]->bottom, hw.list[k]->count, hw.list[k]->ntex, hw.list[k]->vram_bg, hw.list[k]->stale);
            fprintf(stderr, " cible=%d affiche=%d valide=%d\n", hw.cur, hw.display, hw.shown_valid);
        }
    }

    if (getenv("CARD")) {
        FILE *c = fopen(getenv("CARD"), "wb");
        if (c) { fwrite(card, 1, sizeof card, c); fclose(c); }
        fprintf(stderr, "carte : %u trames ecrites, %u blocs occupes\n", m.sio.card_writes, psx_memcard_used(card));
    }
    shot(out, use_hw);
    if (getenv("VRAMOUT")) {           /* toute la VRAM en image 1024x512 */
        FILE *o = fopen(getenv("VRAMOUT"), "wb");
        fprintf(o, "P6\n1024 512\n255\n");
        for (unsigned i = 0; i < 1024u * 512u; ++i) { const uint16_t c = vram[i]; fputc((c & 31) << 3, o); fputc(((c >> 5) & 31) << 3, o); fputc(((c >> 10) & 31) << 3, o); }
        fclose(o);
    }
    if (getenv("RAMOUT")) { FILE *o = fopen(getenv("RAMOUT"), "wb"); fwrite(ram, 1, sizeof ram, o); fclose(o); }
    return 0;
}
