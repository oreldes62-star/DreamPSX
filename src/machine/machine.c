#include "dreampsx/machine.h"
#include "dreampsx/cop0_irq.h"
#include "dreampsx/cop0.h"

bool psx_machine_boot_from_iso(PsxMachine *machine, const PsxIso9660 *iso,
                               PsxBootConfig *config)
{
    PsxBootConfig parsed_config;
    PsxExeInfo exe_info;
    if (!machine || !machine->memory.initialized ||
        !psx_boot_load_from_iso(&machine->memory, iso, &parsed_config,
                                &exe_info))
        return false;

    psx_cpu_reset(&machine->cpu);
    psx_cpu_write_gpr(&machine->cpu, 28u, exe_info.global_pointer);
    psx_cpu_write_gpr(&machine->cpu, 29u, exe_info.initial_stack_pointer);
    machine->cpu.pc = exe_info.entry_pc;
    machine->cpu.next_pc = exe_info.entry_pc + 4u;
    machine->cpu.delay_slot_pending = false;
    machine->cpu.load_delay_pending = false;
    machine->cpu.load_delay_mergeable = false;
    if (config)
        *config = parsed_config;
    return true;
}

bool psx_machine_boot_from_disc(PsxMachine *machine, const uint8_t *image,
                                size_t image_size, PsxBootConfig *config)
{
    PsxIso9660 iso;
    if (!machine || !image ||
        !psx_iso9660_mount(&iso, image, image_size) ||
        !psx_cdrom_mount_iso(&machine->cdrom, image, image_size))
        return false;
    if (!psx_machine_boot_from_iso(machine, &iso, config)) {
        psx_cdrom_unmount(&machine->cdrom);
        psx_irq_set_line(&machine->irq, 2u,
                         psx_cdrom_irq_output(&machine->cdrom));
        psx_machine_refresh_interrupts(machine);
        return false;
    }
    return true;
}

bool psx_machine_mount_disc_image(PsxMachine *machine,
                                  const PsxDiscImage *disc)
{
    if (!machine || !machine->memory.initialized ||
        !machine->cdrom.initialized ||
        !psx_cdrom_mount_disc(&machine->cdrom, disc))
        return false;
    psx_irq_set_line(&machine->irq, 2u,
                     psx_cdrom_irq_output(&machine->cdrom));
    psx_machine_refresh_interrupts(machine);
    return true;
}

bool psx_machine_boot_from_disc_image(PsxMachine *machine,
                                      const PsxDiscImage *disc,
                                      PsxBootConfig *config)
{
    PsxIso9660 iso;
    if (!machine || !machine->memory.initialized ||
        !psx_iso9660_mount_disc(&iso, disc) ||
        !psx_machine_mount_disc_image(machine, disc))
        return false;
    if (!psx_machine_boot_from_iso(machine, &iso, config)) {
        psx_cdrom_unmount(&machine->cdrom);
        psx_irq_set_line(&machine->irq, 2u,
                         psx_cdrom_irq_output(&machine->cdrom));
        psx_machine_refresh_interrupts(machine);
        return false;
    }
    return true;
}

bool psx_machine_boot_from_cue(PsxMachine *machine, const char *cue_text,
                               size_t cue_size, const uint8_t *bin_data,
                               size_t bin_size, PsxBootConfig *config)
{
    PsxDiscImage disc;
    if (!machine ||
        !psx_disc_mount_cue(&disc, cue_text, cue_size, bin_data, bin_size))
        return false;
    return psx_machine_boot_from_disc_image(machine, &disc, config);
}

bool psx_machine_init(PsxMachine *machine,
                      uint8_t *ram, size_t ram_size,
                      const uint8_t *bios, size_t bios_size,
                      uint16_t *gpu_vram, size_t gpu_vram_pixels)
{
    if (!machine || !psx_memory_init(&machine->memory, ram, ram_size,
                                     bios, bios_size)) return false;
    if (!psx_gpu_init(&machine->gpu, gpu_vram, gpu_vram_pixels)) return false;
    machine->gpu_video_clock_region = PSX_VIDEO_CLOCK_NTSC;
    if (!psx_dma_init(&machine->dma)) return false;
    if (!psx_cdrom_init(&machine->cdrom)) return false;
    if (!psx_spu_init(&machine->spu)) return false;
    if (!psx_sio_init(&machine->sio)) return false;
    if (!psx_audio_buffer_init(&machine->audio_output)) return false;
    psx_machine_reset(machine);
    if (!psx_bus_init(&machine->bus, &machine->memory, &machine->irq,
                     &machine->gpu, &machine->timers))
        return false;
    psx_bus_attach_dma(&machine->bus, &machine->dma);
    psx_bus_attach_cdrom(&machine->bus, &machine->cdrom);
    machine->bus.spu = &machine->spu;
    psx_bus_attach_sio(&machine->bus, &machine->sio);
    psx_sio_attach_irq(&machine->sio, &machine->irq);
    return true;
}

void psx_machine_reset(PsxMachine *machine)
{
    if (!machine) return;
    psx_irq_reset(&machine->irq);
    psx_cpu_reset(&machine->cpu);
    psx_gte_reset(&machine->gte);
    psx_gpu_reset(&machine->gpu);
    psx_timers_reset(&machine->timers);
    /* The raster begins in horizontal blank before the first active line. */
    machine->timers.timer[0].sync_signal_active = true;
    psx_dma_reset(&machine->dma);
    psx_cdrom_reset(&machine->cdrom);
    psx_spu_reset(&machine->spu);
    psx_sio_reset(&machine->sio);
    psx_audio_buffer_reset(&machine->audio_output);
    machine->timer2_div8_phase = 0u;
    machine->gpu_scanline_cycle_phase = 0u;
    machine->gpu_scanline_cycle_remainder = 0u;
    machine->gpu_scanline_mode = machine->gpu.display.mode;
    machine->gpu_video_clock_phase = 0u;
    machine->gpu_scanline_video_clock_phase = 0u;
    machine->timer0_dot_phase = 0u;
    {
        PsxGpuDisplayModeInfo mode;
        machine->timer0_dot_divisor =
            psx_gpu_get_display_mode_info(&machine->gpu, &mode) ?
            mode.dot_clock_divisor : 10u;
    }
    machine->cdrom_sector_cycle_phase = 0u;
    machine->spu_audio_cycle_phase = 0u;
    machine->xa_resample_count = 0u;
    machine->xa_resample_index = 0u;
    machine->xa_resample_stage_rate_hz = 0u;
    machine->xa_resample_rate_hz = 0u;
    machine->xa_resample_phase = 0u;
    machine->xa_resample_last_left = 0;
    machine->xa_resample_last_right = 0;
    machine->xa_resample_next_left = 0;
    machine->xa_resample_next_right = 0;
    machine->xa_resample_last_valid = false;
    machine->xa_resample_next_valid = false;
    machine->cop0_status = 0u;
    machine->cop0_cause = 0u;
    machine->cop0_epc = 0u;
    machine->cop0_badvaddr = 0u;
}

bool psx_machine_set_video_clock_region(PsxMachine *machine,
                                        PsxVideoClockRegion region)
{
    if (!machine ||
        (region != PSX_VIDEO_CLOCK_NTSC && region != PSX_VIDEO_CLOCK_PAL))
        return false;
    if (machine->gpu_video_clock_region != region) {
        machine->gpu_video_clock_region = region;
        machine->gpu_video_clock_phase = 0u;
        machine->gpu_scanline_video_clock_phase = 0u;
        machine->gpu_scanline_cycle_phase = 0u;
        machine->gpu_scanline_cycle_remainder = 0u;
        machine->timer0_dot_phase = 0u;
    }
    return true;
}

void psx_machine_refresh_interrupts(PsxMachine *machine)
{
    if (!machine) return;
    machine->cop0_cause =
        psx_cop0_cause_with_irq_controller(machine->cop0_cause,
                                           &machine->irq);
}

bool psx_machine_interrupt_eligible(const PsxMachine *machine)
{
    if (!machine) return false;
    return psx_cop0_interrupt_eligible(machine->cop0_status,
                                       machine->cop0_cause);
}


bool psx_machine_cdrom_advance_sector(PsxMachine *machine)
{
    bool advanced;
    if (!machine) return false;
    advanced = psx_cdrom_advance_sector(&machine->cdrom);
    /* A newly filled data FIFO can satisfy a previously queued DMA3 request. */
    (void)psx_bus_retry_dma(&machine->bus);
    /* Even an end-of-image event can raise INT5, so always refresh IRQ2. */
    psx_irq_set_line(&machine->irq, 2u,
                     psx_cdrom_irq_output(&machine->cdrom));
    psx_machine_refresh_interrupts(machine);
    return advanced;
}

/* Convert a GP1 horizontal video-clock position into the first CPU
 * cycle at or after that position, measured from the current scanline origin.
 * The phase snapshot preserves the asynchronous GPU/CPU clock relationship.
 */
static uint32_t psx_machine_video_position_to_cpu_cycles(
    uint32_t video_position, uint32_t line_cycles,
    uint32_t video_clock_numerator,
    uint32_t line_start_phase)
{
    const uint64_t required = (uint64_t)video_position * 451584u;
    if (required <= line_start_phase)
        return 0u;
    const uint64_t remaining = required - line_start_phase;
    const uint64_t cycles =
        (remaining + video_clock_numerator - 1u) / video_clock_numerator;
    return cycles > line_cycles ? line_cycles : (uint32_t)cycles;
}

/* Timer IRQs map to interrupt controller sources 4, 5 and 6. */
bool psx_machine_timer_advance_clock(PsxMachine *machine, unsigned timer,
                                     PsxTimerClock clock, uint32_t ticks)
{
    uint32_t irq_event_count = 0u;
    if (!machine || !psx_timers_advance_clock_events(
            &machine->timers, timer, clock, ticks, &irq_event_count))
        return false;
    if (irq_event_count != 0u) {
        PsxTimer *source = &machine->timers.timer[timer];
        if ((source->mode & PSX_TIMER_MODE_IRQ_TOGGLE) != 0u) {
            const bool initial_level = source->irq_toggle_state;
            const bool final_level =
                initial_level ^ ((irq_event_count & 1u) != 0u);

            /* Preserve every low-to-high transition in a batched advance.
             * A batch can contain several events, so the final level alone
             * is insufficient: an intermediate rising edge must latch I_STAT.
             */
            if (!initial_level) {
                psx_irq_set_line(&machine->irq, 4u + timer, true);
            } else if (irq_event_count >= 2u) {
                psx_irq_set_line(&machine->irq, 4u + timer, false);
                psx_irq_set_line(&machine->irq, 4u + timer, true);
            }
            if (!final_level)
                psx_irq_set_line(&machine->irq, 4u + timer, false);
            source->irq_toggle_state = final_level;
        } else {
            /* Pulse mode needs one observable rising edge per batch; I_STAT
             * is a latch, so additional pulses cannot add information here. */
            psx_irq_set_line(&machine->irq, 4u + timer, true);
            psx_irq_set_line(&machine->irq, 4u + timer, false);
        }
        psx_machine_refresh_interrupts(machine);
    }
    return true;
}

/* Advance raster events and timers in chronological horizontal segments.
 * GP1(06h) positions are GPU video-clock counts from HSYNC. Convert each
 * edge using the exact rational CPU/GPU ratio and the phase at line origin.
 */
static bool psx_machine_advance_raster_timers(PsxMachine *machine,
                                               uint32_t cycles)
{
    PsxGpuDisplayModeInfo mode;
    const uint32_t current_mode = machine->gpu.display.mode;
    const bool mode_valid =
        psx_gpu_get_display_mode_info(&machine->gpu, &mode);
    if (machine->gpu_scanline_mode != current_mode) {
        /* GP1(08h) changes output format and dot-clock division, not the
         * physical raster oscillator or the current scanline position.
         * Preserve both CPU-cycle and GPU-clock line phases across the write.
         */
        machine->gpu_scanline_mode = current_mode;
        machine->timer0_dot_phase = 0u;
        machine->timer0_dot_divisor = mode_valid ? mode.dot_clock_divisor : 10u;
        /* GP1(08h) resets the GPU's output scanline to zero. Reconcile
         * Timer 1's external VBlank gate immediately, not one line later.
         */
        if (!psx_timers_set_sync_signal(
                &machine->timers, 1u, machine->gpu.display.video_vblank))
            return false;
    }
    const uint32_t video_clock_numerator =
        machine->gpu_video_clock_region == PSX_VIDEO_CLOCK_PAL ?
        709379u : 715909u;
    const uint32_t line_video_clocks =
        machine->gpu_video_clock_region == PSX_VIDEO_CLOCK_PAL ?
        3406u : 3413u;
    const uint32_t h_start = machine->gpu.display.horizontal_start;
    const uint32_t h_end = machine->gpu.display.horizontal_end;

    while (cycles != 0u) {
        const uint64_t line_cycle_accumulated =
            (uint64_t)line_video_clocks * 451584u +
            machine->gpu_scanline_cycle_remainder;
        const uint32_t line_cycle_quotient =
            (uint32_t)(line_cycle_accumulated / video_clock_numerator);
        const uint32_t line_cycle_fraction =
            (uint32_t)(line_cycle_accumulated % video_clock_numerator);
        /* Raster edges occur at the first CPU cycle that reaches the GPU
         * line boundary. Carry the fractional remainder between lines.
         */
        const uint32_t line_cycles = line_cycle_quotient +
            (line_cycle_fraction != 0u ? 1u : 0u) -
            (machine->gpu_scanline_cycle_remainder != 0u ? 1u : 0u);
        const uint32_t next_line_cycle_remainder = line_cycle_fraction;
        uint32_t h_start_cycle =
            psx_machine_video_position_to_cpu_cycles(
                h_start, line_cycles, video_clock_numerator,
                machine->gpu_scanline_video_clock_phase);
        uint32_t h_end_cycle =
            psx_machine_video_position_to_cpu_cycles(
                h_end, line_cycles, video_clock_numerator,
                machine->gpu_scanline_video_clock_phase);
        if (h_start_cycle > line_cycles) h_start_cycle = line_cycles;
        if (h_end_cycle > line_cycles) h_end_cycle = line_cycles;
        if (h_end_cycle <= h_start_cycle) {
            h_start_cycle = line_cycles / 4u;
            h_end_cycle = (line_cycles * 3u) / 4u;
        }
        const uint32_t phase = machine->gpu_scanline_cycle_phase;
        const bool hblank = phase < h_start_cycle || phase >= h_end_cycle;
        if (!psx_timers_set_sync_signal(&machine->timers, 0u, hblank))
            return false;

        uint32_t boundary = line_cycles;
        if (phase < h_start_cycle)
            boundary = h_start_cycle;
        else if (phase < h_end_cycle)
            boundary = h_end_cycle;
        const uint32_t until_boundary = boundary - phase;
        const uint32_t step = cycles < until_boundary ? cycles : until_boundary;
        if (step == 0u) {
            /* Degenerate/clamped boundaries are consumed on the next pass. */
            if (boundary == line_cycles) {
                PsxGpuVideoState video;
                machine->gpu_scanline_cycle_phase = 0u;
                machine->gpu_scanline_cycle_remainder =
                    next_line_cycle_remainder;
                machine->gpu_scanline_video_clock_phase =
                    machine->gpu_video_clock_phase;
                if (!psx_machine_video_advance_scanline(machine, &video))
                    return false;
                continue;
            }
            return false;
        }

        for (unsigned timer = 0u; timer < 2u; ++timer) {
            if (!psx_machine_timer_advance_clock(
                    machine, timer, PSX_TIMER_CLOCK_SYSTEM, step))
                return false;
        }
        /* The GPU video oscillator is asynchronous to the CPU clock.
         * Keep its rational phase across every instruction-sized batch:
         * NTSC 53.693175/33.8688 = 715909/451584,
         * PAL 53.203425/33.8688 = 709379/451584.
         * The physical oscillator region is explicit and independent of
         * GP1(08h), which selects output timing only.
         */
        {
            const uint64_t video_accumulated =
                (uint64_t)machine->gpu_video_clock_phase +
                (uint64_t)step * video_clock_numerator;
            const uint32_t video_ticks = (uint32_t)(
                video_accumulated / 451584u);
            machine->gpu_video_clock_phase = (uint32_t)(
                video_accumulated % 451584u);
            if (machine->timer0_dot_divisor != 0u) {
                const uint64_t dot_accumulated =
                    (uint64_t)machine->timer0_dot_phase + video_ticks;
                const uint32_t dot_ticks = (uint32_t)(
                    dot_accumulated / machine->timer0_dot_divisor);
                machine->timer0_dot_phase = (uint32_t)(
                    dot_accumulated % machine->timer0_dot_divisor);
                if (dot_ticks != 0u &&
                    !psx_machine_timer_advance_clock(
                        machine, 0u, PSX_TIMER_CLOCK_DOT, dot_ticks))
                    return false;
            }
        }

        machine->gpu_scanline_cycle_phase += step;
        cycles -= step;
        if (machine->gpu_scanline_cycle_phase == line_cycles) {
            PsxGpuVideoState video;
            machine->gpu_scanline_cycle_phase = 0u;
            machine->gpu_scanline_cycle_remainder =
                next_line_cycle_remainder;
            machine->gpu_scanline_video_clock_phase =
                machine->gpu_video_clock_phase;
            if (!psx_machine_video_advance_scanline(machine, &video))
                return false;
        }
    }
    return true;
}

/* Feed elapsed system-clock cycles into clocked devices. Raster edges and
 * Timer 0/1 clocks are interleaved at line boundaries; Timer2 /8 keeps its
 * own fractional phase.
 */
bool psx_machine_advance_system_cycles(PsxMachine *machine, uint32_t cycles)
{
    if (!machine || !psx_machine_advance_raster_timers(machine, cycles))
        return false;

    /* SIO serial transfers share the PS1 master-clock domain. */
    psx_sio_advance_cycles(&machine->sio, cycles);

    /* Timer 2 supports both the master clock and master clock /8. */
    if (!psx_machine_timer_advance_clock(machine, 2u,
                                         PSX_TIMER_CLOCK_SYSTEM, cycles))
        return false;

    /* Preserve Timer 2's fractional /8 clock phase across batches. */
    const uint64_t accumulated =
        (uint64_t)machine->timer2_div8_phase + (uint64_t)cycles;
    const uint32_t divided_ticks = (uint32_t)(accumulated / 8u);
    machine->timer2_div8_phase = (uint8_t)(accumulated % 8u);
    if (divided_ticks != 0u &&
        !psx_machine_timer_advance_clock(machine, 2u,
                                         PSX_TIMER_CLOCK_SYSTEM_DIV8,
                                         divided_ticks))
        return false;

    /* Queue CD-DA sectors before rendering samples due at this clock edge. */
    psx_cdrom_advance_cdda_cycles(&machine->cdrom, cycles);

    /* XA sample deadlines share the master clock and must be advanced
     * before the 44.1 kHz output frame at this same clock edge is mixed.
     */
    psx_cdrom_advance_xa_audio_cycles(&machine->cdrom, cycles);

    /* Keep SPU output cadence stable across instruction-sized batches. */
    {
        const uint64_t audio_cycles =
            (uint64_t)machine->spu_audio_cycle_phase + (uint64_t)cycles;
        const size_t due_frames = (size_t)(audio_cycles / 768u);
        machine->spu_audio_cycle_phase = (uint32_t)(audio_cycles % 768u);
        if (due_frames != 0u) {
            size_t queued = 0u;
            if (!psx_machine_render_audio(machine, due_frames, &queued))
                return false;
        }
    }

    /* CD-ROM command completion, XA audio and sector cadence share the PS1 clock. */
    psx_cdrom_advance_cycles(&machine->cdrom, cycles);
    psx_irq_set_line(&machine->irq, 2u,
                     psx_cdrom_irq_output(&machine->cdrom));
    psx_machine_refresh_interrupts(machine);

    if (machine->cdrom.read_active) {
        const uint32_t sector_period =
            psx_cdrom_sector_period_cycles(&machine->cdrom);
        uint64_t phase = (uint64_t)machine->cdrom_sector_cycle_phase +
                         (uint64_t)cycles;

        /* A large clock batch may span several sector deadlines. Preserve
         * the remainder and deliver every sector whose FIFO can be drained
         * immediately (for example by an armed DMA3 request). If PIO leaves
         * a sector in the FIFO, hold the phase at one elapsed deadline so
         * the next sector is delivered as soon as software drains it.
         */
        while (sector_period != 0u && phase >= sector_period &&
               machine->cdrom.read_active &&
               machine->cdrom.data_count == 0u) {
            phase -= sector_period;
            if (!psx_machine_cdrom_advance_sector(machine)) {
                phase = 0u;
                break;
            }
        }

        if (sector_period != 0u && machine->cdrom.read_active &&
            machine->cdrom.data_count != 0u && phase >= sector_period)
            phase = sector_period;
        if (!machine->cdrom.read_active)
            phase = 0u;
        machine->cdrom_sector_cycle_phase = (uint32_t)phase;
    } else {
        machine->cdrom_sector_cycle_phase = 0u;
    }
    return true;
}

/* The PS1 interrupt controller maps VBlank to source 0 (IRQ0). Keep the
 * source level asserted for the complete blanking interval; the controller
 * latches the rising edge and software acknowledges it through I_STAT.
 */
bool psx_machine_video_advance_scanline(PsxMachine *machine,
                                        PsxGpuVideoState *state)
{
    if (!machine || !state ||
        !psx_gpu_video_advance_scanline(&machine->gpu, state))
        return false;

    /* Timer 1 synchronization follows the GPU's VBlank level. The
     * raster scheduler updates it once per scanline; exact vertical-edge
     * sub-line timing remains a future refinement.
     */
    if (!psx_timers_set_sync_signal(&machine->timers, 1u, state->vblank))
        return false;

    /* Timer 1 receives one abstract HBlank clock tick per completed line.
     * Its VBlank synchronization gate is applied by the timer subsystem.
     */
    if (state->hblank_pulse &&
        !psx_machine_timer_advance_clock(machine, 1u,
                                         PSX_TIMER_CLOCK_HBLANK, 1u))
        return false;

    psx_irq_set_line(&machine->irq, 0u, state->vblank);
    psx_machine_refresh_interrupts(machine);
    return true;
}

void psx_machine_raise_exception(PsxMachine *machine, PsxExceptionCode code,
                                 uint32_t badvaddr, bool in_delay_slot,
                                 uint32_t branch_pc)
{
    uint32_t vector;
    if (!machine) return;

    /* Retire the preceding instruction's pending load before exception
     * entry. The faulting instruction itself is not retired.
     */
    if (machine->cpu.load_delay_pending) {
        psx_cpu_write_gpr(&machine->cpu,
                          machine->cpu.load_delay_register,
                          machine->cpu.load_delay_value);
        machine->cpu.load_delay_pending = false;
        machine->cpu.load_delay_mergeable = false;
    }

    machine->cop0_badvaddr = badvaddr;
    vector = psx_cop0_exception_entry(&machine->cop0_status,
                                      &machine->cop0_cause,
                                      &machine->cop0_epc,
                                      code, machine->cpu.pc,
                                      in_delay_slot, branch_pc);
    machine->cpu.pc = vector;
    machine->cpu.next_pc = vector + 4u;
    machine->cpu.delay_slot_pending = false;
}

/* Execute one instruction with the machine's live COP0 register state. */
bool psx_machine_step(PsxMachine *machine)
{
    if (!machine) return false;
    psx_machine_refresh_interrupts(machine);

    /* Interrupts are sampled at instruction boundaries, never between a
     * branch and its delay-slot instruction. The exception entry redirects
     * execution to the selected general exception vector.
     */
    if (!machine->cpu.delay_slot_pending &&
        psx_machine_interrupt_eligible(machine)) {
        psx_machine_raise_exception(machine, PSX_EXCEPTION_INTERRUPT,
                                     0u, false, 0u);
        return true;
    }

    {
        PsxCpu *cpu = &machine->cpu;
        bool in_delay_slot = cpu->delay_slot_pending;
        uint32_t branch_pc = cpu->delay_branch_pc;
        PsxCpuStepResult result = psx_cpu_step_result_with_cop0_gte(
            cpu, &machine->bus, &machine->cop0_status,
            &machine->cop0_cause, &machine->cop0_epc,
            &machine->cop0_badvaddr, &machine->gte);

        /* Feed the CPU's current baseline timing into the shared hardware
         * clock. Timer IRQs are therefore visible at the next instruction
         * boundary, not in the middle of the instruction just executed. */
        if (!psx_machine_advance_system_cycles(
                machine, psx_cpu_last_step_cycles(cpu)))
            return false;

        if (result == PSX_CPU_STEP_OK) return true;

        switch (result) {
        case PSX_CPU_STEP_FETCH_BUS_ERROR:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_BUS_INSTRUCTION,
                                        cpu->fault_address, in_delay_slot,
                                        branch_pc);
            return true;
        case PSX_CPU_STEP_DATA_BUS_ERROR:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_BUS_DATA,
                                        cpu->fault_address, in_delay_slot,
                                        branch_pc);
            return true;
        case PSX_CPU_STEP_ADDRESS_ERROR_LOAD:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_ADDRESS_LOAD,
                                        cpu->fault_address, in_delay_slot,
                                        branch_pc);
            return true;
        case PSX_CPU_STEP_ADDRESS_ERROR_STORE:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_ADDRESS_STORE,
                                        cpu->fault_address, in_delay_slot,
                                        branch_pc);
            return true;
        case PSX_CPU_STEP_OVERFLOW:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_OVERFLOW,
                                        0u, in_delay_slot, branch_pc);
            return true;
        case PSX_CPU_STEP_COPROCESSOR_UNUSABLE:
            /* This exception does not report a bad virtual address. Preserve
             * the previous BadVAddr value instead of replacing it with zero. */
            psx_machine_raise_exception(machine,
                                        PSX_EXCEPTION_COPROCESSOR_UNUSABLE,
                                        machine->cop0_badvaddr,
                                        in_delay_slot, branch_pc);
            return true;
        case PSX_CPU_STEP_SYSCALL:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_SYSCALL,
                                        0u, in_delay_slot, branch_pc);
            return true;
        case PSX_CPU_STEP_BREAKPOINT:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_BREAKPOINT,
                                        0u, in_delay_slot, branch_pc);
            return true;
        case PSX_CPU_STEP_TRAP:
            psx_machine_raise_exception(machine, PSX_EXCEPTION_TRAP,
                                        0u, in_delay_slot, branch_pc);
            return true;
        case PSX_CPU_STEP_RESERVED_INSTRUCTION:
        case PSX_CPU_STEP_UNPREDICTABLE:
            psx_machine_raise_exception(machine,
                                        PSX_EXCEPTION_RESERVED_INSTRUCTION,
                                        0u, in_delay_slot, branch_pc);
            return true;
        case PSX_CPU_STEP_OK:
        default:
            return false;
        }
    }
}

/* Render in small stack blocks so the 16 MB Dreamcast target does not need
 * a large temporary PCM allocation. Audio timing is supplied by the caller.
 */
/* Pop one time-eligible XA source frame. A bounded staging block keeps
 * the CD-ROM FIFO access out of the per-output-sample hot path.
 */
static bool psx_machine_xa_pop_source(PsxMachine *machine,
                                      int16_t *left, int16_t *right,
                                      uint16_t *sample_rate_hz)
{
    if (!machine || !left || !right || !sample_rate_hz) return false;
    if (machine->xa_resample_index >= machine->xa_resample_count) {
        size_t frames = 0u;
        uint16_t reported_rate = 0u;
        machine->xa_resample_index = 0u;
        machine->xa_resample_count = 0u;
        if (machine->cdrom.xa_pcm_sample_rate == 0u ||
            !psx_cdrom_read_xa_audio_timed(
                &machine->cdrom, machine->xa_resample_left,
                machine->xa_resample_right, 128u, &frames,
                &reported_rate) || frames == 0u || reported_rate == 0u)
            return false;
        machine->xa_resample_count = (uint16_t)frames;
        machine->xa_resample_stage_rate_hz = reported_rate;
    }
    *left = machine->xa_resample_left[machine->xa_resample_index];
    *right = machine->xa_resample_right[machine->xa_resample_index];
    *sample_rate_hz = machine->xa_resample_stage_rate_hz;
    ++machine->xa_resample_index;
    return true;
}

static void psx_machine_mix_cdrom_sample(PsxMachine *machine,
                                               int16_t *block,
                                               size_t frame,
                                               int16_t cd_left,
                                               int16_t cd_right,
                                               bool adpcm)
{
    int32_t left, right, mixed;
    if (!machine || !block || machine->cdrom.audio_muted ||
        (adpcm && machine->cdrom.audio_adpcm_muted))
        return;

    left = ((int32_t)cd_left * machine->cdrom.audio_volume[0] +
            (int32_t)cd_right * machine->cdrom.audio_volume[3]) / 128;
    right = ((int32_t)cd_left * machine->cdrom.audio_volume[1] +
             (int32_t)cd_right * machine->cdrom.audio_volume[2]) / 128;

    mixed = (int32_t)block[frame * 2u] + left;
    if (mixed > 32767) mixed = 32767;
    if (mixed < -32768) mixed = -32768;
    block[frame * 2u] = (int16_t)mixed;

    mixed = (int32_t)block[frame * 2u + 1u] + right;
    if (mixed > 32767) mixed = 32767;
    if (mixed < -32768) mixed = -32768;
    block[frame * 2u + 1u] = (int16_t)mixed;
}

bool psx_machine_render_audio(PsxMachine *machine, size_t frame_count,
                              size_t *frames_queued)
{
    int16_t block[128u * PSX_AUDIO_CHANNEL_COUNT];
    size_t queued = 0u;
    if (frames_queued) *frames_queued = 0u;
    if (!machine || !machine->spu.initialized ||
        !machine->audio_output.initialized || !frames_queued)
        return false;

    while (frame_count != 0u) {
        const size_t chunk = frame_count > 128u ? 128u : frame_count;
        size_t rendered = 0u;
        if (!psx_spu_mix_block(&machine->spu, block, chunk, &rendered) ||
            rendered != chunk)
            return false;
        {
            int16_t cdda[128u * PSX_AUDIO_CHANNEL_COUNT];
            const size_t cdda_frames = psx_cdrom_read_cdda_audio(
                &machine->cdrom, cdda, rendered);
            for (size_t frame = 0u; frame < cdda_frames; ++frame)
                psx_machine_mix_cdrom_sample(
                    machine, block, frame, cdda[frame * 2u],
                    cdda[frame * 2u + 1u], false);
        }
        /* A source-rate transition is applied only after the previous
         * staged block has drained, so interpolation never bridges two XA
         * coding formats or sample clocks.
         */
        if (machine->xa_resample_index >= machine->xa_resample_count &&
            machine->cdrom.xa_pcm_sample_rate != 0u &&
            machine->cdrom.xa_pcm_sample_rate !=
                machine->xa_resample_rate_hz) {
            machine->xa_resample_rate_hz =
                machine->cdrom.xa_pcm_sample_rate;
            machine->xa_resample_phase = 0u;
            machine->xa_resample_last_valid = false;
            machine->xa_resample_next_valid = false;
        }
        for (size_t frame = 0u; frame < rendered; ++frame) {
            if (!machine->xa_resample_last_valid) {
                uint16_t source_rate = 0u;
                if (psx_machine_xa_pop_source(
                        machine, &machine->xa_resample_last_left,
                        &machine->xa_resample_last_right, &source_rate)) {
                    machine->xa_resample_rate_hz = source_rate;
                    machine->xa_resample_phase = 0u;
                    machine->xa_resample_last_valid = true;
                }
            }
            if (machine->xa_resample_last_valid &&
                !machine->xa_resample_next_valid) {
                int16_t source_left, source_right;
                uint16_t source_rate = 0u;
                if (psx_machine_xa_pop_source(
                        machine, &source_left, &source_right, &source_rate)) {
                    if (source_rate != machine->xa_resample_rate_hz) {
                        /* Never interpolate across distinct XA sample clocks. */
                        machine->xa_resample_last_left = source_left;
                        machine->xa_resample_last_right = source_right;
                        machine->xa_resample_rate_hz = source_rate;
                        machine->xa_resample_phase = 0u;
                    } else {
                        machine->xa_resample_next_left = source_left;
                        machine->xa_resample_next_right = source_right;
                        machine->xa_resample_next_valid = true;
                    }
                }
            }
            if (machine->xa_resample_last_valid) {
                int32_t sample_left = machine->xa_resample_last_left;
                int32_t sample_right = machine->xa_resample_last_right;
                if (machine->xa_resample_next_valid) {
                    const int64_t delta_left =
                        (int64_t)machine->xa_resample_next_left -
                        machine->xa_resample_last_left;
                    const int64_t delta_right =
                        (int64_t)machine->xa_resample_next_right -
                        machine->xa_resample_last_right;
                    sample_left += (int32_t)(
                        delta_left * machine->xa_resample_phase / 44100u);
                    sample_right += (int32_t)(
                        delta_right * machine->xa_resample_phase / 44100u);
                }
                psx_machine_mix_cdrom_sample(
                    machine, block, frame, (int16_t)sample_left,
                    (int16_t)sample_right, true);
            }
            /* Do not advance the source clock until a look-ahead sample is
             * available; this prevents underruns from skipping XA data.
             */
            if (machine->xa_resample_next_valid &&
                machine->xa_resample_rate_hz != 0u) {
                machine->xa_resample_phase +=
                    machine->xa_resample_rate_hz;
                if (machine->xa_resample_phase >= 44100u) {
                    machine->xa_resample_phase -= 44100u;
                    machine->xa_resample_last_left =
                        machine->xa_resample_next_left;
                    machine->xa_resample_last_right =
                        machine->xa_resample_next_right;
                    machine->xa_resample_next_valid = false;
                }
            }
        }
        /* Drop the held tail after the XA stream and its staging block end. */
        if (machine->xa_resample_index >= machine->xa_resample_count &&
            machine->cdrom.xa_pcm_count == 0u &&
            machine->cdrom.xa_audio_due_frames == 0u &&
            !machine->cdrom.read_active &&
            !machine->xa_resample_next_valid) {
            machine->xa_resample_last_valid = false;
            machine->xa_resample_rate_hz = 0u;
            machine->xa_resample_phase = 0u;
        }
        queued += psx_audio_buffer_write(&machine->audio_output, block,
                                         rendered);
        frame_count -= rendered;
    }
    *frames_queued = queued;
    return true;
}

size_t psx_machine_read_audio(PsxMachine *machine, int16_t *interleaved_stereo,
                              size_t frame_capacity)
{
    if (!machine || !machine->audio_output.initialized) return 0u;
    return psx_audio_buffer_read(&machine->audio_output, interleaved_stereo,
                                 frame_capacity);
}
