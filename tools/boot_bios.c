/* Demarre un BIOS PS1 sur PC (sans disque) et sauvegarde l'image obtenue. Usage : boot_bios bios.bin [secondes_ps1] [f|s] */
#include "dreampsx/fast_cpu.h"
#include "dreampsx/machine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static FILE *g_bin;
static bool rd(void *ctx, size_t off, void *dst, size_t len)
{ (void)ctx; return fseek(g_bin, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, g_bin) == len; }
static PsxDiscImage disc;
int main(int argc, char **argv)
{
    static PsxMachine m; static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
    static uint16_t img[640 * 480];
    uint8_t *ram = aligned_alloc(32, PSX_RAM_SIZE), *bios = aligned_alloc(32, PSX_BIOS_SIZE);
    memset(ram, 0, PSX_RAM_SIZE);
    FILE *f = fopen(argc > 1 ? argv[1] : "bios.bin", "rb");
    if (!f || fread(bios, 1, PSX_BIOS_SIZE, f) != PSX_BIOS_SIZE) { puts("bios illisible"); return 1; }
    fclose(f);
    double secs = argc > 2 ? atof(argv[2]) : 2.0;
    int fast = !(argc > 3 && argv[3][0] == 's');
    if (!psx_machine_init(&m, ram, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE, vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)) return 2;
    psx_machine_reset(&m);
    psx_cdrom_set_command_latency(&m.cdrom, 50000u);
    psx_sio0_set_ack_delay(&m.sio, 300u);
    if (getenv("BTN")) psx_sio0_set_buttons(&m.sio, (uint16_t)strtoul(getenv("BTN"), 0, 16));
    if (getenv("ANALOG")) psx_sio0_set_analog_state(&m.sio, true, 128, 128, 128, 128);
    if (argc > 4) {                       /* disque : fichier .cue + .bin au meme endroit */
        char cue[8192]; FILE *c = fopen(argv[4], "rb"); size_t n = c ? fread(cue, 1, sizeof cue - 1, c) : 0; if (c) fclose(c); cue[n] = 0;
        char binpath[1024]; strncpy(binpath, argv[4], sizeof binpath - 8); char *sl = strrchr(binpath, '/'); strcpy(sl ? sl + 1 : binpath, argc > 5 ? argv[5] : "Snake.bin");
        g_bin = fopen(binpath, "rb"); if (!g_bin) { puts("bin introuvable"); return 3; }
        fseek(g_bin, 0, SEEK_END); size_t sz = (size_t)ftell(g_bin);
        if (!psx_disc_mount_cue_reader(&disc, cue, n, sz, rd, NULL) || !psx_cdrom_mount_disc(&m.cdrom, &disc)) { puts("montage disque echoue"); return 4; }
        psx_irq_set_line(&m.irq, 2u, psx_cdrom_irq_output(&m.cdrom)); psx_machine_refresh_interrupts(&m);
    }
    uint64_t total = (uint64_t)(secs * 33868800.0), done = 0; clock_t t0 = clock();
    while (done < total) {
        uint64_t before = m.elapsed_system_cycles;
        if (getenv("PRESS")) {   /* PRESS=t1,t2,... : appuie sur croix (0.4 s) aux instants indiques (s PS1) */
            const char *p = getenv("PRESS"); uint16_t b = 0xffffu; double now = done / 33868800.0;
            while (*p) { double t = atof(p); if (now >= t && now < t + 0.4) b = (uint16_t)(b & ~0x4000u); while (*p && *p != ',') p++; if (*p == ',') p++; }
            psx_sio0_set_buttons(&m.sio, b);
        }
        if (fast) { if (!psx_fast_run(&m, 338688u)) { printf("arret fast pc=%08x\n", m.cpu.pc); break; } }
        else { while (m.elapsed_system_cycles < before + 338688u) if (!psx_machine_step(&m)) { printf("arret lent pc=%08x\n", m.cpu.pc); goto out; } }
        done += m.elapsed_system_cycles - before;
        if (getenv("TRACE") && (done / 338688u) % 100u == 0u) printf("t=%.2fs pc=%08x sr=%08x cause=%08x i_stat?\n", done / 33868800.0, m.cpu.pc, m.cop0_status, m.cop0_cause);
    }
out:;
    if (getenv("TTY")) {                     /* capture de la sortie texte (putchar/puts/printf du BIOS) pendant N secondes PS1 en mode precis */
        uint64_t n = (uint64_t)(atof(getenv("TTY")) * 33868800.0), c0 = m.elapsed_system_cycles;
        while (m.elapsed_system_cycles - c0 < n) {
            uint32_t pc = m.cpu.pc & 0x1fffffffu, t1 = m.cpu.gpr[9];
            if (getenv("CALLS") && m.cpu.pc == 0x8002ff30u) printf("CdControl cmd=%02x ra=%08x t=%.3f\n", m.cpu.gpr[4], m.cpu.gpr[31], m.elapsed_system_cycles/33868800.0);
            if ((pc == 0xa0u && t1 == 0x3cu) || (pc == 0xb0u && t1 == 0x3du)) { putchar((int)(m.cpu.gpr[4] & 0xffu)); }
            else if ((pc == 0xa0u && (t1 == 0x3eu || t1 == 0x3fu))) { uint32_t a = m.cpu.gpr[4] & 0x1fffffu; fputs("[", stdout); while (a < PSX_RAM_SIZE && ram[a]) putchar(ram[a++]); fputs("]", stdout); }
            if (!psx_machine_step(&m)) break;
        }
        fflush(stdout);
    }
    { FILE *rf = fopen("/tmp/ram.bin", "wb"); fwrite(ram, 1, PSX_RAM_SIZE, rf); fclose(rf); { uint32_t st = 0; psx_gpu_read_status(&m.gpu, &st); printf("GPUSTAT=%08x fill=%d copy=%d rect=%d tri=%d gtri=%d ttri=%d pend=%u pexp=%u tmode=%d cmd=%08x\n", st, m.gpu.gp0_fill_busy, m.gpu.gp0_copy_busy, m.gpu.gp0_rectangle_busy, m.gpu.gp0_triangle_busy, m.gpu.gp0_gouraud_triangle_busy, m.gpu.gp0_textured_triangle_busy, (unsigned)psx_gpu_gp0_pending(&m.gpu), (unsigned)m.gpu.parameter_expected, (int)m.gpu.transfer_mode, m.gpu.command); } printf("sp=%08x ra=%08x\n", m.cpu.gpr[29], m.cpu.gpr[31]); for (int c = 0; c < 7; c++) printf("dma%d chcr=%08x madr=%08x bcr=%08x\n", c, m.dma.channel[c].chcr, m.dma.channel[c].madr, m.dma.channel[c].bcr); }
    if (getenv("HIST")) {                    /* ou le BIOS passe-t-il son temps ? (400 000 instructions) */
        static unsigned cnt[1u << 20];
        for (unsigned i = 0; i < 400000u; i++) { if (m.cpu.pc == 0xb0u && i % 997u == 0u) printf("B0 t1=%02x a0=%08x ra=%08x\n", m.cpu.gpr[9], m.cpu.gpr[4], m.cpu.gpr[31]); cnt[(m.cpu.pc >> 2) & 0xfffffu]++; if (!psx_machine_step(&m)) break; }
        for (int k = 0; k < 8; k++) { unsigned b = 0, bi = 0; for (unsigned j = 0; j < (1u << 20); j++) if (cnt[j] > b) { b = cnt[j]; bi = j; } if (!b) break; printf("pc %08x x%u\n", bi * 4, b); cnt[bi] = 0; }
        printf("sp=%08x\n", m.cpu.gpr[29]);
        if (getenv("SAMPLE")) { for (int k = 0; k < 40; k++) { for (unsigned i = 0; i < 300000u; i++) if (!psx_machine_step(&m)) break; uint32_t is=0,im=0; psx_bus_read32(&m.bus,0x1f801070u,&is); psx_bus_read32(&m.bus,0x1f801074u,&im); printf("S pc=%08x ra=%08x istat=%04x imask=%04x sr=%08x\n", m.cpu.pc, m.cpu.gpr[31], is, im, m.cop0_status); } }
    }
    double dt = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("%s : %.2f s PS1 en %.2f s reels (x%.2f temps reel), pc=%08x\n", fast ? "rapide" : "lent", done / 33868800.0, dt, done / 33868800.0 / dt, m.cpu.pc);
    PsxGpuDisplayModeInfo mi; unsigned W = 320, H = 240;
    if (psx_gpu_get_display_mode_info(&m.gpu, &mi) && mi.width && mi.height) { W = mi.width > 640 ? 640 : mi.width; H = mi.height > 480 ? 480 : mi.height; }
    printf("mode d'affichage : %ux%u%s\n", W, H, mi.interlaced ? " entrelace" : "");
    psx_gpu_scanout_rgb565(&m.gpu, W, H, img, W);
    FILE *o = fopen("/tmp/boot.ppm", "wb"); fprintf(o, "P6\n%u %u\n255\n", W, H);
    unsigned nz = 0;
    for (unsigned i = 0; i < W * H; i++) { uint16_t p = img[i]; nz += p != 0; fputc(((p >> 11) & 31) * 255 / 31, o); fputc(((p >> 5) & 63) * 255 / 63, o); fputc((p & 31) * 255 / 31, o); }
    { unsigned vz = 0; for (size_t i = 0; i < PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT; i++) vz += vram[i] != 0;
      PsxGpuDisplay d; psx_gpu_get_display(&m.gpu, &d);
      printf("vram non nulle : %u px ; affichage start=(%u,%u) desactive=%d mode=%u ; frames=%llu\n", vz, d.start_x, d.start_y, d.disabled, d.mode, (unsigned long long)d.video_frame_counter); }
    { uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT; i++) h = (h ^ vram[i]) * 1099511628211ull;
      printf("hash VRAM %016llx\n", (unsigned long long)h);
      FILE *v = fopen("/tmp/vram.ppm", "wb"); fprintf(v, "P6\n1024 512\n255\n");
      for (int i = 0; i < 1024 * 512; i++) { uint16_t p = vram[i]; fputc((p & 31) * 255 / 31, v); fputc(((p >> 5) & 31) * 255 / 31, v); fputc(((p >> 10) & 31) * 255 / 31, v); }
      fclose(v); }
    fclose(o); printf("pixels non noirs : %u\n", nz);
    return 0;
}
