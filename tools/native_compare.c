/* Verifie une routine native (src/system/native.c) contre le code d'origine du jeu, appel par appel, a l'aide de votre propre disque.
 * A chaque entree : la version native tourne sur l'etat courant, l'etat est remis, l'interpreteur execute l'original, et on compare
 * registres, memoire, memoire rapide, GTE et duree.
 *   native_compare BIOS image.cue de a        (secondes de jeu)
 * PLAY="t:masque:duree,..." : touches ; masque hexadecimal, bits du port manette. */
#include "stdio_game_io.h"
#include "dreampsx/fast_cpu.h"
#include "dreampsx/gpu_hw.h"
#include "dreampsx/machine.h"
#include "dreampsx/native.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLOCK 33868800.0

static uint8_t ram[PSX_RAM_SIZE + 4096u], bios[PSX_BIOS_SIZE], ram_before[PSX_RAM_SIZE], ram_native[PSX_RAM_SIZE];
static uint16_t vram[1024 * 512];
static PsxMachine m, before, native;
static PsxGpuHw hw;
static PsxGameImage image;
static PsxDiscImage disc;

/* Duree d'une instruction dans l'interpreteur rapide, attente du GTE comptee d'avance comme le fait le traducteur. */
static unsigned cost(uint32_t x)
{
    const unsigned op = x >> 26, fn = x & 63u;
    if (op == 0x20 || op == 0x21 || op == 0x23 || op == 0x24 || op == 0x25) return 5u;
    if (op == 0x32) return 2u;
    if (op == 0x12 && ((x >> 25) & 1u)) return psx_gte_command_cycles(x);
    return op == 0 && (fn == 0x18 || fn == 0x19) ? 6u : 1u;
}

static uint16_t buttons(double t)
{
    unsigned pressed = 0u;
    for (const char *p = getenv("PLAY"); p && *p; ) {
        double at = 0, len = 0; unsigned mask = 0u;
        if (sscanf(p, "%lf:%x:%lf", &at, &mask, &len) == 3 && t >= at && t < at + len) pressed |= mask;
        p = strchr(p, ','); if (p) ++p;
    }
    return (uint16_t)~pressed;
}

static bool read_image(void *context, size_t offset, void *out, size_t size) { (void)context; return psx_game_image_read(&image, offset, out, size); }

/* Registres que la suite du code ne relit pas ; signales mais pas comptes comme differences. En general v0, v1, t0-t9. Boucle du decor de Crash 2 :
 * tout ce que 8004204c-800421a8 recharge avant de s'en servir, et que la fin de la fonction reprend de la pile. */
static bool temporary(uint32_t entry, unsigned r)
{
    if (entry == 0x8004204cu) return ((0x8323e1f6u >> r) & 1u) != 0u;
    return r == 2u || r == 3u || (r >= 8u && r <= 15u) || r == 24u || r == 25u;
}

int main(int argc, char **argv)
{
    unsigned long calls = 0, refused = 0, different = 0, temporaries = 0;
    double total = 0.0;
    FILE *f;
    if (argc < 5 || !(f = fopen(argv[1], "rb"))) return 2;
    if (fread(bios, 1, sizeof bios, f) != sizeof bios) return 2;
    fclose(f);
    psx_machine_init(&m, ram, PSX_RAM_SIZE, bios, sizeof bios, vram, 1024 * 512); psx_machine_reset(&m);
    psx_gpu_hw_init(&hw); m.gpu.hw = &hw;
    psx_cdrom_set_command_latency(&m.cdrom, 50000u); psx_sio0_set_ack_delay(&m.sio, 300u);
    if (!psx_game_image_open(&image, &stdio_io, argv[2]) || !psx_disc_mount_cue_reader(&disc, image.cue, image.cue_size, image.size, read_image, NULL)) return 2;
    if (!psx_cdrom_mount_disc(&m.cdrom, &disc)) return 2;
    psx_irq_set_line(&m.irq, 2u, psx_cdrom_irq_output(&m.cdrom));
    m.lite = true;

    const double from = atof(argv[3]), to = atof(argv[4]);
    for (int i = 0; i < from * 100; ++i) { psx_sio0_set_buttons(&m.sio, buttons(i / 100.0)); if (!psx_fast_run(&m, 338688u)) return 2; }
    const uint64_t end = m.elapsed_system_cycles + (uint64_t)((to - from) * CLOCK);
    for (unsigned step = 0u; m.elapsed_system_cycles < end; ) {
        PsxNative found; uint32_t done;
        if ((m.cpu.pc & 3u) == 0u && !m.cpu.delay_slot_pending && !m.cpu.load_delay_pending && psx_native_find(&m, m.cpu.pc, &found)) {
            uint32_t next, cycles, low, high, took = 0u;
            const uint32_t entry = m.cpu.pc, back = m.cpu.gpr[31], status = m.cop0_status;
            bool same = true;
            memcpy(&before, &m, sizeof m); memcpy(ram_before, ram, sizeof ram_before);
            const bool ran = psx_native_run(&m, &found, &next, &cycles, &low, &high);
            memcpy(&native, &m, sizeof m); memcpy(ram_native, ram, sizeof ram_native);
            memcpy(&m, &before, sizeof m); memcpy(ram, ram_before, sizeof ram_before);
            m.cop0_status &= ~1u;                                          /* pas d'interruption au milieu */
            while (ran ? took < cycles || (m.cpu.pc != next && took < cycles + 64u) : m.cpu.pc != back) {            /* la sortie, a la duree annoncee */
                took += cost(*(const uint32_t *)(const void *)(ram + (m.cpu.pc & 0x1ffffcu)));
                (void)psx_fast_run_ex(&m, 1u << 30, 1u, &done);
            }
            m.cop0_status = status;
            if (m.gte.busy_cycles != 0u) psx_gte_advance_cycles(&m.gte, m.gte.busy_cycles);          /* resultat encore en route */
            ++calls; if (!ran) { ++refused; continue; }
            total += took;
            for (unsigned r = 0u; r < 32u; ++r) if (m.cpu.gpr[r] != native.cpu.gpr[r]) { if (temporary(entry, r)) ++temporaries; else same = false; }
            for (unsigned r = 0u; r < 32u; ++r) {
                uint32_t a = 0u, b = 0u;
                (void)psx_gte_read_data(&m.gte, (uint8_t)r, &a); (void)psx_gte_read_data(&native.gte, (uint8_t)r, &b);
                if (a != b) same = false;
            }
            if (memcmp(ram_native, ram, sizeof ram_native) || memcmp(native.memory.scratchpad, m.memory.scratchpad, 1024) ||
                memcmp(native.gte.control, m.gte.control, sizeof m.gte.control) || took != cycles || m.cpu.pc != next) same = false;
            if (!same && different++ < 8u) printf("difference : routine %08x a %.3f s, duree %u / %u\n", (unsigned)entry, (double)m.elapsed_system_cycles / CLOCK, took, cycles);
            continue;
        }
        psx_sio0_set_buttons(&m.sio, buttons((double)m.elapsed_system_cycles / CLOCK));
        (void)psx_fast_run_ex(&m, 1u << 30, 1u, &done);
        if (++step % 600u == 0u) (void)psx_fast_run_ex(&m, 1100u, 0xffffffffu, &done);     /* pas a pas, les interruptions ne passent jamais */
    }
    printf("%lu appels, %lu refuses, %lu differents, %lu temporaires differents ; %.1f %% du temps de jeu\n", calls, refused, different, temporaries, 100.0 * total / ((to - from) * CLOCK));
    return different != 0ul;
}
