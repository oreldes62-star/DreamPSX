/* Reglages par jeu : numero du disque et recherche par la forme du code (mots inventes, aucun contenu de jeu). */
#include "dreampsx/tweaks.h"
#include <assert.h>
#include <string.h>

static uint8_t ram[PSX_RAM_SIZE + PSX_RAM_MARGIN], bios[PSX_BIOS_SIZE];
static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine m;
static uint32_t word(uint32_t a) { uint32_t v; memcpy(&v, ram + a, 4); return v; }

int main(void)
{
    static const uint32_t code[14] = { 0xac405428u, 0x0c00a649u, 0x24040001u, 0x3c028009u, 0x8c42542cu, 0u, 0x10400008u, 0x3c02800au,
                                       0x0c00a68au, 0u, 0x3c02800bu, 0x8c438c54u, 0x3c02800au, 0xac43bc60u };
    char id[12];
    PsxTweaks t;
    assert(strcmp(psx_tweaks_id_from_path("cdrom:\\SLUS_004.02;1", id), "SLUS-00402") == 0);
    assert(strcmp(psx_tweaks_id_from_path("SCES_012.37", id), "SCES-01237") == 0);
    assert(psx_tweaks_id_from_path("cdrom:\\MAIN.EXE;1", id)[0] == 0);
    assert(psx_tweaks_id_from_path("", id)[0] == 0);
    assert(psx_machine_init(&m, ram, PSX_RAM_SIZE, bios, sizeof bios, vram, sizeof vram / sizeof vram[0]));
    /* jeu inconnu : rien ne change */
    memcpy(ram + 0x23450, code, sizeof code);
    memset(&t, 0, sizeof t);
    strcpy(t.id, "SLUS-99999");
    for (unsigned i = 0; i < 100; i++) { m.elapsed_system_cycles += 2000000u; psx_tweaks_run(&t, &m); }
    assert(memcmp(ram + 0x23450, code, sizeof code) == 0 && t.active == 0u);
    /* Tekken 3 : seul l'appel est retire, ou qu'il soit */
    memset(&t, 0, sizeof t);
    strcpy(t.id, "SLUS-00402");
    for (unsigned i = 0; i < 100; i++) { m.elapsed_system_cycles += 2000000u; psx_tweaks_run(&t, &m); }
    assert(t.active == 1u && word(0x23450 + 32) == 0u);
    for (unsigned i = 0; i < 14; i++) if (i != 8) assert(word(0x23450 + 4 * i) == code[i]);
    /* programme recharge ailleurs : retrouve */
    memset(ram + 0x23450, 0x55, sizeof code);
    memcpy(ram + 0x101000, code, sizeof code);
    for (unsigned i = 0; i < 100; i++) { m.elapsed_system_cycles += 34000000u; psx_tweaks_run(&t, &m); }
    assert(word(0x101000 + 32) == 0u && word(0x23450) == 0x55555555u);
    return 0;
}
