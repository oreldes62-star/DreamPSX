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


static uint16_t run_interlaced_frame(PsxMachine *machine, bool pal,
                                     bool chunked)
{
    const uint32_t line_cycles = pal ? 2169u : 2153u;
    const unsigned lines = pal ? 625u : 525u;
    uint32_t remaining = line_cycles * lines;
    uint16_t count = 0u;

    psx_machine_reset(machine);
    assert(psx_gpu_gp1_write(machine->gpu.initialized ? &machine->gpu : NULL,
                             0x08000000u | (pal ? 0x2cu : 0x24u)));
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));

    if (chunked) {
        static const uint32_t chunks[] = {
            1u, 17u, 1023u, 2152u, 4097u, 31u, 8191u, 257u
        };
        size_t index = 0u;
        while (remaining != 0u) {
            uint32_t step = chunks[index %
                (sizeof(chunks) / sizeof(chunks[0]))];
            if (step > remaining) step = remaining;
            assert(psx_machine_advance_system_cycles(machine, step));
            remaining -= step;
            ++index;
        }
    } else {
        assert(psx_machine_advance_system_cycles(machine, remaining));
    }

    assert(machine->gpu.display.video_scanline == 0u);
    assert(!machine->gpu.display.field_odd);
    assert(machine->gpu.display.video_frame_counter == 1u);
    assert(psx_timers_read16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
    return count;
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


    /* Timer 0 receives the resolution-dependent GPU dot clock. Test all
     * five horizontal divisors in NTSC and PAL, preserving fractional GPU
     * clocks across arbitrary CPU instruction-sized chunks. */
    {
        static const unsigned divisors[5] = {10u, 8u, 5u, 4u, 7u};
        for (unsigned pal = 0u; pal < 2u; ++pal) {
            const uint32_t line_cycles = pal ? 2169u : 2153u;
            const uint32_t gpu_clocks = pal ? 3406u : 3413u;
            for (unsigned hres = 0u; hres < 5u; ++hres) {
                const uint32_t mode = (pal ? 8u : 0u) |
                    (hres == 4u ? 0x40u : hres);
                psx_machine_reset(&machine);
                assert(psx_gpu_gp1_write(&machine.gpu,
                                          0x08000000u | mode));
                assert(psx_timers_write16(&machine.timers,
                    PSX_TIMER_BASE_ADDR + 4u,
                    (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
                if (pal == 0u && hres == 0u) {
                    const uint32_t chunks[] = {1u, 1000u, 1152u};
                    for (size_t i = 0u; i < sizeof(chunks) /
                         sizeof(chunks[0]); ++i)
                        assert(psx_machine_advance_system_cycles(
                            &machine, chunks[i]));
                } else {
                    assert(psx_machine_advance_system_cycles(
                        &machine, line_cycles));
                }
                uint16_t dot_count = 0u;
                assert(psx_timers_read16(&machine.timers,
                    PSX_TIMER_BASE_ADDR, &dot_count));
                assert(dot_count == gpu_clocks / divisors[hres]);
            }
        }
    }


    /* Timer 1 HBlank clock fires at GP1(06h)'s horizontal end, not at
     * the end of the full scanline. Default NTSC end=0xC00 maps to
     * master cycle 1938 of the 2153-cycle line. */
    psx_machine_reset(&machine);
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_machine_advance_system_cycles(&machine, 1937u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 0u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 1u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 2153u - 1938u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 1u);
    }


    /* GP1(06h) changes the horizontal edge. End=0x800 moves HBlank
     * to master cycle 1292; the event remains exact across split calls. */
    psx_machine_reset(&machine);
    assert(psx_gpu_gp1_write(&machine.gpu,
        0x06000000u | (0x800u << 12u) | 0x200u));
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_machine_advance_system_cycles(&machine, 1291u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 0u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 1u);
    }

    /* PAL uses a different GPU/master-clock ratio. The same GP1(06h)
     * horizontal end must therefore land at cycle 1305, with no early
     * Timer 1 edge and no duplicate pulse at the end of the line. */
    psx_machine_reset(&machine);
    assert(psx_gpu_gp1_write(&machine.gpu,
        0x06000000u | (0x800u << 12u) | 0x200u));
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000008u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_machine_advance_system_cycles(&machine, 1304u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 0u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 1u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 2169u - 1305u));
    {
        uint16_t hblank_count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &hblank_count));
        assert(hblank_count == 1u);
    }


    /* GP1(08h) restarts the raster origin even when writing the same
     * display mode. A partial old line must not leak into the new line's
     * HBlank threshold or fractional GPU-clock phase. */
    psx_machine_reset(&machine);
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_machine_advance_system_cycles(&machine, 1000u));
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_machine_advance_system_cycles(&machine, 1937u));
    {
        uint16_t count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
        assert(count == 0u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    {
        uint16_t count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
        assert(count == 1u);
    }

    /* GP1(06h) may be rewritten while the raster is already partway
     * through a line. The new horizontal end is evaluated against the
     * current line phase: moving it ahead must produce one edge at the
     * newly programmed position, not at the old default position. */
    psx_machine_reset(&machine);
    assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
    assert(psx_timers_write16(&machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_machine_advance_system_cycles(&machine, 1000u));
    assert(psx_gpu_gp1_write(&machine.gpu,
        0x06000000u | (0x800u << 12u) | 0x200u));
    assert(psx_machine_advance_system_cycles(&machine, 291u));
    {
        uint16_t count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
        assert(count == 0u);
    }
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    {
        uint16_t count = 0u;
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &count));
        assert(count == 1u);
    }

    /* Interlaced frame timing must be independent of CPU cycle batching.
     * NTSC is 262+263 lines; PAL is 312+313. Timer 1 counts one HBlank
     * per line, and both fields must return to the even-field frame origin.
     */
    for (unsigned pal = 0u; pal < 2u; ++pal) {
        const unsigned expected_lines = pal ? 625u : 525u;
        const uint16_t bulk = run_interlaced_frame(&machine, pal != 0u,
                                                    false);
        const uint16_t chunked = run_interlaced_frame(&machine, pal != 0u,
                                                       true);
        assert(bulk == expected_lines);
        assert(chunked == bulk);
    }

    free(vram);
    free(bios);
    free(ram);
    return 0;
}
