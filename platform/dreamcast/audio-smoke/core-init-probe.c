#include <kos.h>
#include <stdint.h>
#include <stdio.h>

#include "dreampsx/machine.h"

/* Match the production frontend's exact PS1 backing-store sizes, but do
 * nothing beyond initializing the core. This isolates machine_init() from
 * every GPU/DMA/CD-ROM/audio/input smoke test and the AICA backend. */
static uint8_t psx_ram[PSX_RAM_SIZE];
static uint8_t psx_bios[PSX_BIOS_SIZE];
static uint16_t psx_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine psx_machine;

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DreamPSX CORE INIT PROBE\n");
    printf("KOS booted. Starting PS1 machine_init()...\n");

    if (!psx_machine_init(&psx_machine, psx_ram, sizeof(psx_ram),
                          psx_bios, sizeof(psx_bios), psx_vram,
                          PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)) {
        printf("CORE INIT: returned failure\n");
        for (;;) thd_sleep(1000);
    }

    printf("CORE INIT: SUCCESS\n");
    printf("CPU/GPU/DMA/CD-ROM/SPU structures initialized.\n");
    for (;;) {
        thd_sleep(1000);
        printf("CORE INIT PROBE: alive\n");
    }
}
