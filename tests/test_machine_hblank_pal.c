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

    /* PAL uses 2169 master-clock cycles per line and 3406 GPU clocks.
     * With HBlank at GPU clock 700, the edge falls between master cycles
     * 445 and 446. Timer 1 must observe the edge on cycle 446. */
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000008u));
    assert(psx_gpu_gp1_write(&machine.gpu,
        0x06000000u | (0x400u << 12u) | 700u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));

    assert(psx_machine_advance_system_cycles(&machine, 445u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 0u);

    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(psx_timers_read16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    assert(count == 1u);

    /* Finish the first PAL line, then verify the same fractional timing
     * is reproduced on the next line without accumulating drift. */
    assert(psx_machine_advance_system_cycles(&machine, 2169u - 446u));
    assert(psx_machine_advance_system_cycles(&machine, 445u));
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
