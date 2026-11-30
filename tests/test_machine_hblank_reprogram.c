#include "dreampsx/machine.h"

#include <assert.h>
#include <stdlib.h>

int main(void)
{
    PsxMachine machine;
    uint8_t *ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *vram = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    uint16_t count = 0u;

    assert(ram && bios && vram);
    assert(psx_machine_init(&machine, ram, PSX_RAM_SIZE,
                            bios, PSX_BIOS_SIZE, vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));

    /* Start NTSC raster timing and select Timer 1's HBlank clock. */
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));

    /* At cycle 1000 the default HBlank edge (cycle 1938) is still ahead.
     * Move GP1(06h)'s end to 0x400, whose edge is cycle 646. Since the
     * raster has already passed that position, HBlank must assert on the
     * next scheduler tick rather than being lost until the next line. */
    assert(psx_machine_advance_system_cycles(&machine, 1000u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 0u);

    assert(psx_gpu_gp1_write(&machine.gpu,
        0x06000000u | (0x400u << 12u) | 0x200u));
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 1u);

    /* Reaching the end of this line must not emit a duplicate HBlank. */
    assert(psx_machine_advance_system_cycles(&machine, 1152u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 1u);

    /* The next line must produce exactly one new edge at cycle 646. */
    assert(psx_machine_advance_system_cycles(&machine, 645u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 1u);
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 2u);

    free(vram);
    free(bios);
    free(ram);
    return 0;
}
