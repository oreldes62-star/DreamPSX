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

static void test_timer2_div8_instruction_boundaries(PsxMachine *machine)
{
    const uint32_t timer2_mode = 3u << PSX_TIMER_MODE_CLOCK_SHIFT;
    psx_machine_reset(machine);
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE + 4u,
        (uint16_t)timer2_mode));

    /* Eight NOPs each consume one baseline CPU cycle. Timer 2's /8
     * divider must carry its phase across individual instruction steps. */
    for (unsigned i = 0u; i < 8u; ++i)
        assert(psx_bus_write32(&machine->bus, i * 4u, 0u));
    machine->cpu.pc = 0u;
    machine->cpu.next_pc = 4u;

    for (unsigned i = 0u; i < 7u; ++i) {
        assert(psx_machine_step(machine));
        assert(psx_cpu_last_step_cycles(&machine->cpu) == 1u);
        assert(machine->timer2_div8_phase == i + 1u);
        assert(machine->timers.timer[2].counter == 0u);
    }
    assert(psx_machine_step(machine));
    assert(machine->timer2_div8_phase == 0u);
    assert(machine->timers.timer[2].counter == 1u);
}

static uint16_t run_timer1_mode(PsxMachine *machine, unsigned sync_mode,
                                unsigned lines, bool pal, bool chunked)
{
    const uint16_t mode = (uint16_t)(
        PSX_TIMER_MODE_SYNC_ENABLE |
        (sync_mode << PSX_TIMER_MODE_SYNC_SHIFT) |
        (1u << PSX_TIMER_MODE_CLOCK_SHIFT));
    const uint32_t line_cycles = pal ? 2169u : 2153u;
    uint32_t remaining = line_cycles * lines;
    uint16_t counter = 0u;

    assert(psx_machine_set_video_clock_region(
        machine, pal ? PSX_VIDEO_CLOCK_PAL : PSX_VIDEO_CLOCK_NTSC));
    psx_machine_reset(machine);
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, mode));

    if (chunked) {
        const uint32_t chunks[] = {
            1u, line_cycles - 1u, 3u, 1024u, 4096u, 17u
        };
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

static uint16_t run_timer0_active_dot_ticks(PsxMachine *machine,
                                                  uint32_t horizontal_range,
                                                  bool pal, bool chunked)
{
    uint16_t counter = 0u;
    const uint16_t mode = (uint16_t)(
        PSX_TIMER_MODE_SYNC_ENABLE |
        (0u << PSX_TIMER_MODE_SYNC_SHIFT) |
        (1u << PSX_TIMER_MODE_CLOCK_SHIFT));

    assert(psx_machine_set_video_clock_region(
        machine, pal ? PSX_VIDEO_CLOCK_PAL : PSX_VIDEO_CLOCK_NTSC));
    psx_machine_reset(machine);
    assert(psx_gpu_gp1_write(&machine->gpu, 0x08000001u));
    if (horizontal_range != 0u)
        assert(psx_gpu_gp1_write(&machine->gpu, horizontal_range));
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + 4u, mode));

    if (chunked) {
        /* Split around the custom [1024,2048) GP1(06h) edges:
         * NTSC: 646/1292 CPU cycles; PAL: 652/1304 CPU cycles.
         */
        const uint32_t ntsc_default[] = {322u, 1u, 1614u, 1u, 215u};
        const uint32_t pal_default[] = {325u, 1u, 1629u, 1u, 213u};
        const uint32_t ntsc_custom[] = {645u, 1u, 645u, 1u, 861u};
        const uint32_t pal_custom[] = {651u, 1u, 651u, 1u, 865u};
        const uint32_t *chunks;
        if (horizontal_range == 0u)
            chunks = pal ? pal_default : ntsc_default;
        else
            chunks = pal ? pal_custom : ntsc_custom;
        for (size_t i = 0u; i < 5u; ++i)
            assert(psx_machine_advance_system_cycles(machine, chunks[i]));
    } else {
        assert(psx_machine_advance_system_cycles(machine, pal ? 2169u : 2153u));
    }

    assert(psx_timers_read16(&machine->timers,
        PSX_TIMER_BASE_ADDR, &counter));
    return counter;
}

static void configure_timing_invariance_machine(PsxMachine *machine)
{
    const uint16_t timer_mode = (uint16_t)(
        PSX_TIMER_MODE_IRQ_TARGET | PSX_TIMER_MODE_IRQ_REPEAT);
    const uint16_t timer2_mode = (uint16_t)(
        timer_mode | (1u << PSX_TIMER_MODE_CLOCK_SHIFT));
    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR,
                           (uint16_t)((1u << 4u) | (1u << 5u) | (1u << 6u))));
    assert(psx_timers_write16(&machine->timers, PSX_TIMER_BASE_ADDR + 8u, 997u));
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 1301u));
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE + 8u, 251u));
    assert(psx_timers_write16(&machine->timers, PSX_TIMER_BASE_ADDR + 4u,
                              timer_mode));
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, timer_mode));
    assert(psx_timers_write16(&machine->timers,
        PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE + 4u, timer2_mode));
}

static void test_shared_clock_batch_invariance(void)
{
    PsxMachine bulk;
    PsxMachine chunked;
    uint8_t *bulk_ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bulk_bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *bulk_vram = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    uint8_t *chunk_ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *chunk_bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *chunk_vram = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    assert(bulk_ram && bulk_bios && bulk_vram &&
           chunk_ram && chunk_bios && chunk_vram);
    assert(psx_machine_init(&bulk, bulk_ram, PSX_RAM_SIZE, bulk_bios,
        PSX_BIOS_SIZE, bulk_vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    assert(psx_machine_init(&chunked, chunk_ram, PSX_RAM_SIZE, chunk_bios,
        PSX_BIOS_SIZE, chunk_vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    configure_timing_invariance_machine(&bulk);
    configure_timing_invariance_machine(&chunked);

    /* The same 20,000 master cycles must produce identical timer counts,
     * IRQ latches and fractional clock phases regardless of caller batching.
     * Irregular chunks deliberately cross scanline and /8 boundaries.
     */
    assert(psx_machine_advance_system_cycles(&bulk, 20000u));
    {
        const uint32_t chunks[] = {1u, 7u, 2152u, 3u, 4093u, 768u,
                                   17u, 5000u, 7959u};
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
            assert(psx_machine_advance_system_cycles(&chunked, chunks[i]));
    }
    for (unsigned timer = 0u; timer < 3u; ++timer)
        assert(bulk.timers.timer[timer].counter ==
               chunked.timers.timer[timer].counter);
    assert(psx_irq_read_stat(&bulk.irq) == psx_irq_read_stat(&chunked.irq));
    assert(bulk.cop0_cause == chunked.cop0_cause);
    assert(bulk.timer2_div8_phase == chunked.timer2_div8_phase);
    assert(bulk.gpu_scanline_cycle_phase == chunked.gpu_scanline_cycle_phase);
    assert(bulk.gpu_scanline_cycle_remainder ==
           chunked.gpu_scanline_cycle_remainder);
    assert(bulk.gpu_video_clock_phase == chunked.gpu_video_clock_phase);
    assert(bulk.timer0_dot_phase == chunked.timer0_dot_phase);

    free(chunk_vram); free(chunk_bios); free(chunk_ram);
    free(bulk_vram); free(bulk_bios); free(bulk_ram);
}

static void run_mixed_timer_clocks(PsxMachine *machine, bool pal,
                                   bool chunked)
{
    const uint32_t line_cycles = pal ? 2169u : 2153u;
    const uint16_t external_clock = (uint16_t)(
        1u << PSX_TIMER_MODE_CLOCK_SHIFT);

    assert(psx_machine_set_video_clock_region(
        machine, pal ? PSX_VIDEO_CLOCK_PAL : PSX_VIDEO_CLOCK_NTSC));
    psx_machine_reset(machine);
    assert(psx_gpu_gp1_write(&machine->gpu, 0x08000001u));
    psx_irq_write_mask(&machine->irq, 0x0070u);
    machine->cop0_status = PSX_COP0_STATUS_IEC | (1u << 10u);

    /* Run all three hardware clock domains at once:
     * Timer 0 = GPU dot clock, Timer 1 = HBlank pulses,
     * Timer 2 = system clock divided by eight. Each must independently
     * latch its IRQ while the other two clocks are also advancing.
     */
    for (unsigned timer = 0u; timer < 3u; ++timer) {
        const uint32_t base = PSX_TIMER_BASE_ADDR +
                              timer * PSX_TIMER_STRIDE;
        assert(psx_timers_write16(&machine->timers, base + 8u, 1u));
        assert(psx_timers_write16(&machine->timers, base + 4u,
            (uint16_t)(external_clock | PSX_TIMER_MODE_IRQ_TARGET |
                       PSX_TIMER_MODE_IRQ_REPEAT)));
    }

    if (!chunked) {
        assert(psx_machine_advance_system_cycles(machine, line_cycles));
    } else if (pal) {
        const uint32_t chunks[] = {325u, 1u, 700u, 930u, 1u, 212u};
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
            assert(psx_machine_advance_system_cycles(machine, chunks[i]));
    } else {
        const uint32_t chunks[] = {322u, 1u, 700u, 914u, 1u, 215u};
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
            assert(psx_machine_advance_system_cycles(machine, chunks[i]));
    }

    assert(machine->timers.timer[0].counter != 0u);
    assert(machine->timers.timer[1].counter == 1u);
    assert(machine->timers.timer[2].counter == line_cycles / 8u);
    assert(machine->timer2_div8_phase == line_cycles % 8u);

    assert((psx_irq_read_stat(&machine->irq) & 0x0070u) == 0x0070u);
    psx_machine_refresh_interrupts(machine);
    assert((machine->cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
    for (unsigned source = 4u; source <= 6u; ++source) {
        psx_irq_write_stat(&machine->irq, (uint16_t)~(1u << source));
        psx_machine_refresh_interrupts(machine);
        if (source != 6u) {
            assert((psx_irq_read_stat(&machine->irq) & 0x0070u) != 0u);
            assert((machine->cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
        }
    }
    assert((psx_irq_read_stat(&machine->irq) & 0x0070u) == 0u);
    assert((machine->cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
}

static void test_mixed_timer_clock_batch_invariance(void)
{
    PsxMachine bulk;
    PsxMachine chunked;
    uint8_t *bulk_ram;
    uint8_t *bulk_bios;
    uint16_t *bulk_vram;
    uint8_t *chunk_ram;
    uint8_t *chunk_bios;
    uint16_t *chunk_vram;

    init_machine(&bulk, &bulk_ram, &bulk_bios, &bulk_vram);
    init_machine(&chunked, &chunk_ram, &chunk_bios, &chunk_vram);

    for (unsigned region = 0u; region < 2u; ++region) {
        const bool pal = region != 0u;
        run_mixed_timer_clocks(&bulk, pal, false);
        run_mixed_timer_clocks(&chunked, pal, true);

        for (unsigned timer = 0u; timer < 3u; ++timer)
            assert(bulk.timers.timer[timer].counter ==
                   chunked.timers.timer[timer].counter);
        assert(bulk.timer0_dot_phase == chunked.timer0_dot_phase);
        assert(bulk.timer2_div8_phase == chunked.timer2_div8_phase);
        assert(bulk.gpu_scanline_cycle_phase ==
               chunked.gpu_scanline_cycle_phase);
        assert(bulk.gpu_video_clock_phase == chunked.gpu_video_clock_phase);
    }

    free(chunk_vram);
    free(chunk_bios);
    free(chunk_ram);
    free(bulk_vram);
    free(bulk_bios);
    free(bulk_ram);
}

static void test_timer_toggle_irq_edges(PsxMachine *machine)
{
    const uint32_t timer2 = PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE;
    const uint16_t irq_bit = (uint16_t)(1u << 6u);
    const uint16_t mode = (uint16_t)(
        PSX_TIMER_MODE_RESET_AT_TARGET | PSX_TIMER_MODE_IRQ_TARGET |
        PSX_TIMER_MODE_IRQ_REPEAT |
        PSX_TIMER_MODE_IRQ_TOGGLE);

    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR, irq_bit));
    assert(psx_bus_write16(&machine->bus, timer2 + 8u, 1u));
    assert(psx_bus_write16(&machine->bus, timer2 + 4u, mode));

    /* Each target match toggles the timer output. I_STAT latches only the
     * low-to-high edge, and its W0C acknowledgement is independent.
     */
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 1u));
    assert(machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);

    assert(psx_bus_write16(&machine->bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~irq_bit));
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) == 0u);

    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 1u));
    assert(!machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) == 0u);

    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 1u));
    assert(machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);

    /* A batched pair of events returns the toggle output to its starting
     * level but still contains a rising edge that must latch I_STAT.
     */
    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR, irq_bit));
    assert(psx_bus_write16(&machine->bus, timer2 + 8u, 1u));
    assert(psx_bus_write16(&machine->bus, timer2 + 4u, mode));
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 2u));
    assert(!machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);

    /* Start the batch from a high output. Three events must contain an
     * intermediate low-to-high edge, then finish low; I_STAT must still
     * latch that edge even though the final source level is inactive.
     */
    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR, irq_bit));
    assert(psx_bus_write16(&machine->bus, timer2 + 8u, 1u));
    assert(psx_bus_write16(&machine->bus, timer2 + 4u, mode));
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 1u));
    assert(machine->timers.timer[2].irq_toggle_state);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~irq_bit));
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) == 0u);
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 3u));
    assert(!machine->timers.timer[2].irq_toggle_state);
    assert((machine->irq.source_level & irq_bit) == 0u);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);

    /* Without IRQ_REPEAT, toggle mode changes the output only once. Clearing
     * I_STAT while the output remains high must not fabricate another edge.
     */
    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR, irq_bit));
    assert(psx_bus_write16(&machine->bus, timer2 + 8u, 1u));
    assert(psx_bus_write16(&machine->bus, timer2 + 4u,
        (uint16_t)(PSX_TIMER_MODE_RESET_AT_TARGET |
                   PSX_TIMER_MODE_IRQ_TARGET |
                   PSX_TIMER_MODE_IRQ_TOGGLE)));
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 3u));
    assert(machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~irq_bit));
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) == 0u);
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 2u));
    assert(machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) == 0u);
}

static void test_timer_target_overflow_single_irq_and_mode_reset(PsxMachine *machine)
{
    const uint32_t timer2 = PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE;
    const uint16_t irq_bit = (uint16_t)(1u << 6u);
    const uint16_t mode = (uint16_t)(
        PSX_TIMER_MODE_IRQ_TARGET | PSX_TIMER_MODE_IRQ_OVERFLOW |
        PSX_TIMER_MODE_IRQ_REPEAT | PSX_TIMER_MODE_IRQ_TOGGLE);
    uint16_t observed_mode = 0u;

    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR, irq_bit));
    assert(psx_bus_write16(&machine->bus, timer2 + 8u, 0u));
    assert(psx_bus_write16(&machine->bus, timer2 + 4u, mode));
    /* Arrange for one increment to wrap 0xffff -> 0 and hit target 0.
     * Target and overflow flags occur on the same tick and must create
     * exactly one toggle transition, not two.
     */
    assert(psx_bus_write16(&machine->bus, timer2, 0xffffu));
    assert(psx_machine_timer_advance_clock(
        machine, 2u, PSX_TIMER_CLOCK_SYSTEM, 1u));
    assert(machine->timers.timer[2].counter == 0u);
    assert(machine->timers.timer[2].irq_toggle_state);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);
    assert(psx_bus_read16(&machine->bus, timer2 + 4u, &observed_mode));
    assert((observed_mode & PSX_TIMER_MODE_REACHED_TARGET) != 0u);
    assert((observed_mode & PSX_TIMER_MODE_REACHED_OVERFLOW) != 0u);

    /* Reprogramming MODE resets the timer's toggle output to inactive.
     * This deasserts the IRQ input but deliberately leaves the independently
     * latched I_STAT request for software to acknowledge.
     */
    assert(psx_bus_write16(&machine->bus, timer2 + 4u, mode));
    assert(!machine->timers.timer[2].irq_toggle_state);
    assert((machine->irq.source_level & irq_bit) == 0u);
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) != 0u);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~irq_bit));
    assert((psx_irq_read_stat(&machine->irq) & irq_bit) == 0u);
}

static void test_timer_irq_mmio_round_trip(PsxMachine *machine)
{
    const uint16_t irq_mask = (uint16_t)(
        (1u << 4u) | (1u << 5u) | (1u << 6u));
    const uint16_t common_mode = (uint16_t)(
        PSX_TIMER_MODE_IRQ_TARGET | PSX_TIMER_MODE_IRQ_REPEAT);
    uint16_t mode_value = 0u;

    psx_machine_reset(machine);
    assert(psx_bus_write16(&machine->bus, PSX_IRQ_MASK_ADDR, irq_mask));

    /* Configure through the CPU-visible register interface:
     * Timer 0 = GPU dots, Timer 1 = HBlank pulses, Timer 2 = system clock.
     */
    assert(psx_bus_write16(&machine->bus, PSX_TIMER_BASE_ADDR + 8u, 1u));
    assert(psx_bus_write16(&machine->bus, PSX_TIMER_BASE_ADDR + 4u,
        (uint16_t)(common_mode | (1u << PSX_TIMER_MODE_CLOCK_SHIFT))));
    assert(psx_bus_write16(&machine->bus,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 1u));
    assert(psx_bus_write16(&machine->bus,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(common_mode | (1u << PSX_TIMER_MODE_CLOCK_SHIFT))));
    assert(psx_bus_write16(&machine->bus,
        PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE + 8u, 1u));
    assert(psx_bus_write16(&machine->bus,
        PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE + 4u, common_mode));

    assert(psx_machine_advance_system_cycles(machine, 2153u));
    assert((psx_irq_read_stat(&machine->irq) & irq_mask) == irq_mask);

    /* MODE read exposes the target event flag and clears only that
     * timer's read-to-clear status; it must not acknowledge I_STAT.
     */
    for (unsigned timer = 0u; timer < PSX_TIMER_COUNT; ++timer) {
        const uint32_t mode_addr = PSX_TIMER_BASE_ADDR +
            timer * PSX_TIMER_STRIDE + 4u;
        assert(psx_bus_read16(&machine->bus, mode_addr, &mode_value));
        assert((mode_value & PSX_TIMER_MODE_REACHED_TARGET) != 0u);
        assert((psx_irq_read_stat(&machine->irq) &
                (1u << (4u + timer))) != 0u);
        assert(psx_bus_write16(&machine->bus, PSX_IRQ_STAT_ADDR,
            (uint16_t)~(1u << (4u + timer))));
        assert((psx_irq_read_stat(&machine->irq) &
                (1u << (4u + timer))) == 0u);
    }
}

int main(void)
{
    PsxMachine machine;
    uint8_t *ram;
    uint8_t *bios;
    uint16_t *vram;
    init_machine(&machine, &ram, &bios, &vram);
    test_shared_clock_batch_invariance();
    test_mixed_timer_clock_batch_invariance();
    test_timer_irq_mmio_round_trip(&machine);
    test_timer_toggle_irq_edges(&machine);
    test_timer_target_overflow_single_irq_and_mode_reset(&machine);
    test_timer2_div8_instruction_boundaries(&machine);

    /* Timer 1 synchronization is driven by VBlank, while its selected
     * external clock is HBlank (one tick per scanline). */
    assert(run_timer1_mode(&machine, 0u, 16u, false, false) == 1u);
    assert(run_timer1_mode(&machine, 0u, 17u, false, false) == 2u);

    /* Mode 1 resets at the VBlank rising edge but continues to count. */
    assert(run_timer1_mode(&machine, 1u, 16u, false, false) == 16u);
    assert(run_timer1_mode(&machine, 1u, 17u, false, false) == 17u);

    /* Mode 2 resets at the VBlank rising edge and counts only while
     * VBlank is active: lines 1 through 15 in this startup window.
     */
    assert(run_timer1_mode(&machine, 2u, 16u, false, false) == 15u);

    /* Mode 3 waits for the first VBlank edge, then free-runs. */
    assert(run_timer1_mode(&machine, 3u, 16u, false, false) == 16u);
    assert(run_timer1_mode(&machine, 3u, 17u, false, false) == 17u);

    /* Timer 1's VBlank synchronization and HBlank clock pulse cadence
     * must produce the same line counts on the PAL physical oscillator.
     */
    for (unsigned sync_mode = 0u; sync_mode < 4u; ++sync_mode) {
        const uint16_t ntsc = run_timer1_mode(
            &machine, sync_mode, 17u, false, false);
        const uint16_t pal = run_timer1_mode(
            &machine, sync_mode, 17u, true, false);
        const uint16_t pal_chunked = run_timer1_mode(
            &machine, sync_mode, 17u, true, true);
        assert(pal == ntsc);
        assert(pal_chunked == pal);
    }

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

    /* Timer 0 counts GPU dots only while HBlank is inactive in sync
     * mode 0. GP1(06h)'s default [512,3072) interval is 2560 video
     * clocks, or exactly 320 dots in 320-pixel mode (divider 8).
     */
    assert(run_timer0_active_dot_ticks(&machine, 0u, false, false) == 320u);
    assert(run_timer0_active_dot_ticks(&machine, 0u, false, true) == 320u);
    /* The default interval must produce the same number of GPU dots on
     * the PAL oscillator, even when execution is split at both HBlank edges.
     */
    assert(run_timer0_active_dot_ticks(&machine, 0u, true, false) == 320u);
    assert(run_timer0_active_dot_ticks(&machine, 0u, true, true) == 320u);

    /* A custom [1024,2048) display interval is 1024 video clocks,
     * therefore 128 Timer 0 dots in 320-pixel mode.
     */
    assert(run_timer0_active_dot_ticks(&machine, 0x06800400u,
                                        false, false) == 128u);
    assert(run_timer0_active_dot_ticks(&machine, 0x06800400u,
                                        false, true) == 128u);
    /* Repeat the custom range with the PAL physical oscillator. The
     * CPU-cycle boundaries differ, but the GPU-dot count must not.
     */
    assert(run_timer0_active_dot_ticks(&machine, 0x06800400u,
                                        true, false) == 128u);
    assert(run_timer0_active_dot_ticks(&machine, 0x06800400u,
                                        true, true) == 128u);

    /* Every tested mode must be invariant to how master-clock cycles are
     * batched around the raster's scanline boundaries. */
    for (unsigned sync_mode = 0u; sync_mode < 4u; ++sync_mode) {
        const uint16_t bulk = run_timer1_mode(&machine, sync_mode, 17u, false, false);
        const uint16_t chunked = run_timer1_mode(&machine, sync_mode, 17u, false, true);
        assert(chunked == bulk);
    }

    free(vram);
    free(bios);
    free(ram);
    return 0;
}
