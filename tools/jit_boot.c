/* Demarre un BIOS + un disque avec le JIT SH4 sous qemu-sh4 : vitesse, compteurs, empreinte et image de la VRAM.
 * Usage : jit_boot bios.bin jeu.cue jeu.bin secondes_avant secondes_mesurees [seconde de l'appui sur START, ou croix avec X=1]
 * Compilation : tools/jit_boot.sh. Variables : EXACT=1 (sans mode allege), HW=1 (capture PowerVR, comme le frontend), PROG=1 (avancement). */
#define _GNU_SOURCE
#include "dreampsx/gpu_hw.h"
#include "dreampsx/jit.h"
#include "dreampsx/machine.h"
#include "dreampsx/tweaks.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
static FILE *g_bin;
static bool rd(void *x, size_t off, void *d, size_t n) { (void)x; return !fseek(g_bin, (long)off, SEEK_SET) && fread(d, 1, n, g_bin) == n; }
static uint32_t *code;
#ifdef JIT_MMIO_HIST
unsigned long mmio_hist[2048][2];
#endif
#ifdef JIT_DEBUG_COST
extern struct { uint32_t runs, pc; uint16_t n, host; uint32_t ins[24]; } J_cost[];      /* tools/jit_cost.py */
#endif
#ifndef CODE_BYTES
#define CODE_BYTES (17u << 18)       /* tampon de code, comme sur Dreamcast ; plus petit, il tourne plus vite sur lui-meme */
#endif
static double now(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return (double)t.tv_sec + t.tv_nsec * 1e-9; }
/* PLAY="t:masque:duree,..." : boutons PS1 (hexa, 1 = appuye) a la seconde t, comme hw_dump */
static uint16_t play(double t)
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
int main(int c, char **v)
{
    static PsxMachine m; static PsxDiscImage disc;
    static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
    static uint8_t ram[PSX_RAM_SIZE + PSX_RAM_MARGIN] __attribute__((aligned(32))), bios[PSX_BIOS_SIZE] __attribute__((aligned(32)));
    static char cue[4096]; FILE *f;
    if (c < 6) return 1;
    f = fopen(v[1], "rb"); if (!f || fread(bios, 1, sizeof bios, f) != sizeof bios) return 2; fclose(f);
    f = fopen(v[2], "rb"); if (!f) return 3; size_t n = fread(cue, 1, sizeof cue - 1, f); fclose(f);
    g_bin = fopen(v[3], "rb"); if (!g_bin) return 4; fseek(g_bin, 0, SEEK_END); size_t sz = (size_t)ftell(g_bin);
    psx_machine_init(&m, ram, PSX_RAM_SIZE, bios, sizeof bios, vram, sizeof vram / 2); psx_machine_reset(&m);
    psx_cdrom_set_command_latency(&m.cdrom, 50000u); psx_sio0_set_ack_delay(&m.sio, 300u);
    if (!psx_disc_mount_cue_reader(&disc, cue, n, sz, rd, NULL) || !psx_cdrom_mount_disc(&m.cdrom, &disc)) return 5;
    psx_irq_set_line(&m.irq, 2u, psx_cdrom_irq_output(&m.cdrom)); psx_machine_refresh_interrupts(&m);
    code = mmap(NULL, CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (!psx_jit_init(&m, code, CODE_BYTES)) return 6;
    m.lite = !getenv("EXACT"); m.audio_muted = getenv("MUTE") != NULL;
    static PsxGpuHw hw; if (getenv("HW")) { psx_gpu_hw_init(&hw); m.gpu.hw = &hw; }
    const unsigned a = (unsigned)(atof(v[4]) * 100), b = a + (unsigned)(atof(v[5]) * 100);
    const unsigned st = c > 6 ? (unsigned)(atof(v[6]) * 100) : 0xffffffffu;
    static PsxTweaks tweaks; if (!getenv("NOTWEAK")) psx_tweaks_init(&tweaks, &disc);
    fprintf(stderr, "disque %s\n", tweaks.id);
    PsxJitStats s0 = {0}, s1; double t0 = 0;
    for (unsigned i = 0; i < b; i++) {
        if (i == a) { psx_jit_get_stats(&s0);
#ifdef JIT_MMIO_HIST
            memset(mmio_hist, 0, sizeof mmio_hist);
#endif
#ifdef JIT_DEBUG_COST
            {  for (unsigned k = 0; k < 60000; k++) J_cost[k].runs = 0; }
#endif
            t0 = now(); }
        psx_sio0_set_buttons(&m.sio, i >= st && i < st + 20u ? (getenv("X") ? 0xbfffu : 0xfff7u) : play(i / 100.0));
        if (getenv("PROG") && i % 100 == 0) { PsxJitStats q; psx_jit_get_stats(&q); fprintf(stderr, "%u s pc=%08x cpu %.1f traduits=%lu segments=%lu vidages=%lu/%lu blocs=%lu lents=%lu abandons=%lu\n", i / 100, m.cpu.pc, now(), (unsigned long)q.blocks_compiled, (unsigned long)q.evictions, (unsigned long)q.flushes, (unsigned long)q.invalidations, (unsigned long)q.block_runs, (unsigned long)q.fallback_steps, (unsigned long)q.bails); }
        { const uint32_t was = tweaks.active; psx_tweaks_run(&tweaks, &m); if (tweaks.active != was) fprintf(stderr, "%u s : retouche %x a %08x\n", i / 100u, tweaks.active, tweaks.at[0]); }
        if (!psx_jit_run(&m, 338688u)) { printf("ARRET pc=%08x i=%u\n", m.cpu.pc, i); break; }
    }
    const double t = now() - t0; psx_jit_get_stats(&s1);
    uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < sizeof vram / 2; i++) h = (h ^ vram[i]) * 1099511628211ull;
    printf("duree %.2fs (x%.2f) | par s PS1 : ins %.0fk blocs %.0fk lents %.1fk mmio %.1fk abandons %.1fk attente %.0f%% traduits %.0f (%lu o) | vram %08lx\n", t, atof(v[5]) / t,
            (s1.insns_in_blocks - s0.insns_in_blocks) / 1e3 / atof(v[5]), (s1.block_runs - s0.block_runs) / 1e3 / atof(v[5]), (s1.fallback_steps - s0.fallback_steps) / 1e3 / atof(v[5]),
            (s1.mmio_fast - s0.mmio_fast) / 1e3 / atof(v[5]), (s1.bails - s0.bails) / 1e3 / atof(v[5]), (s1.idle_cycles - s0.idle_cycles) / 338688.0 / atof(v[5]), (double)(s1.blocks_compiled - s0.blocks_compiled) / atof(v[5]), (unsigned long)(s1.code_bytes / (s1.blocks_compiled + 1u)), (unsigned long)h);
#ifdef JIT_MMIO_HIST
    for (int k = 0; k < 12; k++) { unsigned b = 0, w = 0; for (unsigned i = 0; i < 2048; i++) for (unsigned j = 0; j < 2; j++) if (mmio_hist[i][j] > mmio_hist[b][w]) { b = i; w = j; }
        if (!mmio_hist[b][w]) break; printf("  %s %08x : %.1fk/s\n", w ? "ecrit" : "lit  ", 0x1f801000u + b * 2u, mmio_hist[b][w] / 1e3 / atof(v[5])); mmio_hist[b][w] = 0; }
#endif
#ifdef JIT_DEBUG_COST
    {  f = fopen(getenv("COST") ? getenv("COST") : "/tmp/cost.raw", "wb"); fwrite(J_cost, sizeof J_cost[0], 60000, f); fclose(f); }
#endif
#ifdef JIT_DEBUG_HIST
    { extern uint32_t J_hist[132]; for (int k = 0; k < 14; k++) { unsigned b = 0; for (unsigned i = 0; i < 128; i++) if (J_hist[i] > J_hist[b]) b = i;
        if (!J_hist[b]) break; printf("  %s %02x : %lu\n", b < 64 ? "op" : "special", b & 63u, (unsigned long)J_hist[b]); J_hist[b] = 0; } }
#endif
    f = fopen("/tmp/vram.raw", "wb"); if (f) { fwrite(vram, 1, sizeof vram, f); fclose(f); }
    return 0;
}
