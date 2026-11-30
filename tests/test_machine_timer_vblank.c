#include "dreampsx/machine.h"

#include <assert.h>
#include <stdlib.h>

static void init_machine(PsxMachine *machine, uint8_t **ram_out,
                         uint8_t **bios_out, uint16_t **vram_out)
{
    *ram_out = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    *bios_out = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    *vram_out = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    assert(*ram_out && *bios_out && *vram_out);
    assert(psx_machine_init(machine, *ram_out, PSX_RAM_SIZE,
                            *bios_out, PSX_BIOS_SIZE, *vram_out,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
}

static uint16_t run_timer1_mode(PsxMachine *machine, unsigned sync_mode,
                                unsigned lines, bool chunked)
{
    const uint16_t mode = (uint16_t)(
        PSX_TIMER_MODE_SYNC_ENABLE |
        (sync_mode << PSX_TIMER_MODE_SYNC_SHIFT) |
        (1u << PSX_TIMER_MODE_CLOCK_SHIFT));
    const uint32_t line_cycles = 2153u;
    uint32_t remaining = line_cycles * lines;
    uint16_t counter = 0u;

    psx_machine_reset(machine);
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, mode));

    if (chunked) {
        const uint32_t chunks[] = {1u, 2152u, 3u, 1024u, 4096u, 17u};
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
            const uint32_t step = chunks[i] < remaining ?
                                  chunks[i] : remaining;
            if (step != 0u) {
                assert(psx_machine_advance_system_cycles(machine, step));
                remaining -= step;
            }
        }
    }
    if (remaining != 0u)
        assert(psx_machine_advance_system_cycles(machine, remaining));

    assert(psx_timers_read16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &counter));
    return counter;
}

int main(void)
{
    PsxMachine machine;
    uint8_t *ram;
    uint8_t *bios;
    uint16_t *vram;
    init_machine(&machine, &ram, &bios, &vram);

    /* Timer 1 synchronization is driven by VBlank, while its selected
     * external clock is HBlank (one tick per scanline). */
    assert(run_timer1_mode(&machine, 0u, 16u, false) == 1u);
    assert(run_timer1_mode(&machine, 0u, 17u, false) == 2u);

    /* Mode 1 resets at the VBlank rising edge but continues to count. */
    assert(run_timer1_mode(&machine, 1u, 16u, false) == 16u);
    assert(run_timer1_mode(&machine, 1u, 17u, false) == 17u);

    /* Mode 2 resets at the VBlank rising edge and counts only while
     * VBlank is active: lines 1 through 15 in this startup window.
     */
    assert(run_timer1_mode(&machine, 2u, 16u, false) == 15u);

    /* Mode 3 waits for the first VBlank edge, then free-runs. */
    assert(run_timer1_mode(&machine, 3u, 16u, false) == 16u);
    assert(run_timer1_mode(&machine, 3u, 17u, false) == 17u);

    /* GP1(08h) resets the GPU output timing state. Timer 1 must see
     * the corresponding VBlank level change immediately on the next
     * machine-clock advance, rather than remaining gated by the old field.
     */
    psx_machine_reset(&machine);
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        PSX_TIMER_MODE_SYNC_ENABLE));
    assert(psx_timers_set_sync_signal(&machine.timers, 1u, true));
    assert(machine.timers.timer[1].sync_signal_active);
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000001u));
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(!machine.timers.timer[1].sync_signal_active);
    assert(machine.timers.timer[1].counter == 1u);

    /* Every tested mode must be invariant to how master-clock cycles are
     * batched around the raster's scanline boundaries. */
    for (unsigned sync_mode = 0u; sync_mode < 4u; ++sync_mode) {
        const uint16_t bulk = run_timer1_mode(&machine, sync_mode, 17u, false);
        const uint16_t chunked = run_timer1_mode(&machine, sync_mode, 17u, true);
        assert(chunked == bulk);
    }


    /* Timer 0 receives the resolution-dependent GPU dot clock. One NTSC
     * line is 3413 GPU clocks: /10 yields 341 dots, /8 yields 426.
     * Splitting the master-clock interval must not change the result. */
    psx_machine_reset(&machine);
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(psx_machine_advance_system_cycles(&machine, 1000u));
    assert(psx_machine_advance_system_cycles(&machine, 1152u));
    {
        uint16_t dot_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &dot_count));
        assert(dot_count == 341u);
    }

    /* Switching to 320-pixel mode selects the /8 dot divider. */
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000001u));
    assert(psx_timers_write16(&machine.timers, PSX_TIMER_BASE_ADDR, 0u));
    assert(psx_machine_advance_system_cycles(&machine, 2153u));
    {
        uint16_t dot_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &dot_count));
        assert(dot_count == 426u);
    }

    free(vram);
    free(bios);
    free(ram);
    return 0;
}
