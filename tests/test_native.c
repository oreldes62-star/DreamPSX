/* Les routines natives ne doivent se declencher que sur leur code exact : ici, jamais. La comparaison avec l'original
 * demande le disque du jeu : tools/native_compare.c. */
#include "dreampsx/native.h"
#include "dreampsx/machine.h"
#include <stdio.h>
#include <string.h>

static uint8_t ram[PSX_RAM_SIZE + 4096u], bios[PSX_BIOS_SIZE];
static uint16_t vram[1024 * 512];
static PsxMachine m;

int main(void)
{
    PsxNative found;
    const uint32_t first = 0x27bdfff0u, sixth = 0x361001b6u;
    psx_machine_init(&m, ram, PSX_RAM_SIZE, bios, sizeof bios, vram, 1024 * 512);
    if (psx_native_find(&m, 0x80036cacu, &found)) { puts("memoire vide reconnue"); return 1; }
    memcpy(ram + 0x36cacu, &first, 4u); memcpy(ram + 0x36cacu + 24u, &sixth, 4u);
    if (psx_native_find(&m, 0x80036cacu, &found)) { puts("debut seul reconnu"); return 1; }
    if (psx_native_find(&m, 0x80036caeu, &found) || psx_native_find(&m, 0x801ffff0u, &found) || psx_native_find(&m, 0xbfc00000u, &found)) { puts("adresse invalide reconnue"); return 1; }
    return 0;
}
