#include "dreampsx/machine.h"
#include "dreampsx/gpu_hw.h"
#include "dreampsx/cop0_irq.h"
#include "dreampsx/cop0.h"
#include <string.h>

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

bool psx_machine_boot_from_cue(PsxMachine *machine, const char *cue_text,
                               size_t cue_size, const uint8_t *bin_data,
                               size_t bin_size, PsxBootConfig *config)
{
    PsxDiscImage disc;
    PsxIso9660 iso;
    if (!machine || !machine->memory.initialized ||
        !machine->cdrom.initialized ||
        !psx_disc_mount_cue(&disc, cue_text, cue_size, bin_data, bin_size) ||
        !psx_iso9660_mount_disc(&iso, &disc) ||
        !psx_cdrom_mount_disc(&machine->cdrom, &disc))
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

bool psx_machine_boot_from_cue_reader(
    PsxMachine *machine, const char *cue_text, size_t cue_size,
    size_t source_size, PsxDiscReadAt read_at, void *read_context,
    PsxBootConfig *config)
{
    PsxDiscImage disc;
    PsxIso9660 iso;
    if (!machine || !machine->memory.initialized ||
        !machine->cdrom.initialized ||
        !psx_disc_mount_cue_reader(&disc, cue_text, cue_size, source_size,
                                   read_at, read_context) ||
        !psx_iso9660_mount_disc(&iso, &disc) ||
        !psx_cdrom_mount_disc(&machine->cdrom, &disc))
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


bool psx_machine_boot_from_bin_reader(
    PsxMachine *machine, size_t source_size, PsxDiscReadAt read_at,
    void *read_context, PsxBootConfig *config)
{
    PsxDiscImage disc;
    PsxIso9660 iso;
    if (!machine || !machine->memory.initialized ||
        !machine->cdrom.initialized ||
        !psx_disc_mount_bin_auto_reader(&disc, source_size, read_at,
                                        read_context) ||
        !psx_iso9660_mount_disc(&iso, &disc) ||
        !psx_cdrom_mount_disc(&machine->cdrom, &disc))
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

static void machine_lazy_sync(void *machine);

bool psx_machine_init(PsxMachine *machine,
                      uint8_t *ram, size_t ram_size,
                      const uint8_t *bios, size_t bios_size,
                      uint16_t *gpu_vram, size_t gpu_vram_pixels)
{
    if (!machine || !psx_memory_init(&machine->memory, ram, ram_size,
                                     bios, bios_size)) return false;
    if (!psx_gpu_init(&machine->gpu, gpu_vram, gpu_vram_pixels)) return false;
    if (!psx_dma_init(&machine->dma)) return false;
    if (!psx_cdrom_init(&machine->cdrom)) return false;
    if (!psx_spu_init(&machine->spu)) return false;
    if (!psx_sio0_init(&machine->sio)) return false;
    if (!psx_audio_buffer_init(&machine->audio_output)) return false;
    /* options choisies ensuite par le frontend : valeurs sures par defaut, meme si la structure n'etait pas a zero */
    machine->lite = false;
    machine->audio_muted = false;
    machine->lite_audio_due = 0u;
    machine->debug_noadv = false;
    machine->debug_spu_skip = false;
    machine->fast_timing = false;
    machine->defer_advance = false;
    machine->deferred_cycles = 0u;
    psx_machine_reset(machine);
    if (!psx_bus_init(&machine->bus, &machine->memory, &machine->irq,
                     &machine->gpu, &machine->timers))
        return false;
    psx_bus_attach_dma(&machine->bus, &machine->dma);
    psx_bus_attach_cdrom(&machine->bus, &machine->cdrom);
    psx_bus_attach_sio(&machine->bus, &machine->sio);
    machine->bus.spu = &machine->spu;
    machine->bus.mdec = &machine->mdec;
    machine->bus.lazy_quiet = machine->bus.lazy_pending = 0u;
    machine->bus.lazy_sync = machine_lazy_sync;
    machine->bus.lazy_machine = machine;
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
    psx_dma_reset(&machine->dma);
    machine->bus.lazy_quiet = machine->bus.lazy_pending = 0u;
    machine->bus.write_queue_count = 0u;
    machine->bus.write_queue_drain_cycles_remaining = 0u;
    machine->bus.cdrom_dma_cycles_remaining = 0u;
    machine->bus.cdrom_dma_control = 0u;
    machine->bus.cdrom_dma_payload_before = 0u;
    machine->bus.cdrom_dma_headers_before = 0u;
    machine->bus.cdrom_dma_in_progress = false;
    machine->bus.cdrom_dma_completion_pending = false;
    machine->bus.cdrom_dma_suspended = false;
    psx_cdrom_reset(&machine->cdrom);
    psx_spu_reset(&machine->spu);
    psx_sio0_reset(&machine->sio);
    psx_mdec_reset(&machine->mdec);
    psx_audio_buffer_reset(&machine->audio_output);
    machine->timer2_div8_phase = 0u;
    machine->gpu_dot_divider_phase = 0u;
    machine->gpu_gp0_service_phase = 0u;
    machine->gpu_dot_divisor = 0u;
    machine->gpu_line_clock_count = 0u;
    machine->gpu_hblank_fired = false;
    machine->gpu_timing_initialized = false;
    machine->gpu_timing_pal = false;
    machine->gpu_mode_generation_initialized = false;
    machine->gpu_mode_generation = 0u;
    machine->gpu_clock_phase = 0u;
    machine->gpu_scanline_cycle_phase = 0u;
    machine->cdrom_sector_cycle_phase = 0u;
    machine->spu_audio_cycle_phase = 0u;
    psx_xa_resampler_reset(&machine->xa_resampler);
    machine->elapsed_system_cycles = 0u;
    machine->deferred_cycles = 0u;
    machine->defer_advance = false;
    machine->fast_timing = false;
    machine->cop0_status = 0x00400000u; /* BEV=1 : exceptions vers le BIOS apres reset */
    machine->cop0_cause = 0u;
    machine->cop0_epc = 0u;
    machine->cop0_badvaddr = 0u;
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
    /* Even an end-of-image event can raise INT5, so always refresh IRQ2. */
    psx_irq_set_line(&machine->irq, 2u,
                     psx_cdrom_irq_output(&machine->cdrom));
    psx_machine_refresh_interrupts(machine);
    return advanced;
}

/* Timer IRQs map to interrupt controller sources 4, 5 and 6. */
bool psx_machine_timer_advance_clock(PsxMachine *machine, unsigned timer,
                                     PsxTimerClock clock, uint32_t ticks)
{
    uint8_t irq_sources = 0u;
    if (!machine || !psx_timers_advance_clock(&machine->timers, timer,
                                               clock, ticks, &irq_sources))
        return false;
    if ((irq_sources & (1u << timer)) != 0u) {
        psx_irq_set_line(&machine->irq, 4u + timer, true);
        psx_irq_set_line(&machine->irq, 4u + timer, false);
        psx_machine_refresh_interrupts(machine);
    }
    return true;
}

/* Feed elapsed system-clock cycles into the three root counters.
 * Timer2's divide-by-eight clock is modeled with a persistent remainder so
 * splitting the same interval across calls cannot change the result.
 */
/* Sur SH4 (pas de diviseur 64 bits materiel) chaque division uint64 coute des centaines de cycles : on reste en 32 bits
 * des que les valeurs le permettent (cas courant : tranches de quelques dizaines de cycles). Resultat identique. */
static inline void acc_divmod(uint32_t phase, uint32_t step, uint32_t mul, uint32_t d,
                              uint32_t *q, uint32_t *r)
{
    if (step <= 16384u && mul <= 65535u) {
        const uint32_t a = phase + step * mul;
        *q = a / d;
        *r = a % d;
    } else {
        const uint64_t a = (uint64_t)phase + (uint64_t)step * (uint64_t)mul;
        *q = (uint32_t)(a / d);
        *r = (uint32_t)(a % d);
    }
}

/* Trame audio suivante venant du disque (XA ou CDDA). *have : une trame a ete lue. */
static bool machine_cd_frame(PsxMachine *machine, int16_t *left, int16_t *right, bool *have)
{
    *have = false;
    if (machine->cdrom.cdda_play_active) {
        if (machine->xa_resampler.have_previous || machine->xa_resampler.have_next) psx_xa_resampler_reset(&machine->xa_resampler);
        /* le secteur suivant est charge au moment precis ou le precedent est epuise : les blocs de 64 trames ne tombent pas juste sur les
         * secteurs de 588, et un chargement a heure fixe en perdrait la fin */
        if (machine->cdrom.cdda_pcm_index >= PSX_CDROM_CDDA_SECTOR_FRAMES && machine->cdrom.read_active &&
            (machine->cdrom.data_count == 0u || machine->cdrom.command_latency_cycles != 0u)) {
            (void)psx_machine_cdrom_advance_sector(machine);
            machine->cdrom_sector_cycle_phase = 0u;
        }
        *have = psx_cdrom_read_cdda_sample(&machine->cdrom, left, right);
        return true;
    }
    while (psx_xa_resampler_needs_input(&machine->xa_resampler)) {
        int16_t l = 0, r = 0;
        size_t n = 0u;
        uint16_t rate = 0u;
        if (!psx_cdrom_read_xa_audio_timed(&machine->cdrom, &l, &r, 1u, &n, &rate)) return false;
        if (n == 0u) {
            if (machine->xa_resampler.have_previous || machine->xa_resampler.have_next) psx_xa_resampler_reset(&machine->xa_resampler);
            break;
        }
        if (rate == 0u) rate = machine->cdrom.xa_audio_clock_rate_hz;
        if (machine->xa_resampler.input_rate_hz != rate && !psx_xa_resampler_init(&machine->xa_resampler, rate)) return false;
        if (!psx_xa_resampler_push(&machine->xa_resampler, l, r)) return false;
    }
    *have = psx_xa_resampler_read(&machine->xa_resampler, left, right);
    return true;
}

static bool machine_render_audio_lite(PsxMachine *machine, unsigned frames)
{
    int16_t out[64u * 2u], cd[64u * 2u];
    const bool cd_on = machine->cdrom.cdda_play_active || machine->cdrom.xa_pcm_count != 0u ||
                       machine->xa_resampler.have_previous || machine->xa_resampler.have_next;
    if (cd_on) {
        for (unsigned f = 0u; f < frames; ++f) {
            bool have;
            cd[f * 2u] = cd[f * 2u + 1u] = 0;
            if (!machine_cd_frame(machine, &cd[f * 2u], &cd[f * 2u + 1u], &have)) return false;
            if (!have) cd[f * 2u] = cd[f * 2u + 1u] = 0;
        }
    }
    if (!machine->debug_spu_skip) psx_spu_mix_lite(&machine->spu, cd_on ? cd : NULL, out, frames, machine->audio_muted);
    else memset(out, 0, sizeof out);
    if (psx_spu_take_irq_event(&machine->spu)) {
        psx_irq_set_line(&machine->irq, 9u, true);
        psx_irq_set_line(&machine->irq, 9u, false);
        psx_machine_refresh_interrupts(machine);
    }
    if (!machine->audio_muted) (void)psx_audio_buffer_write(&machine->audio_output, out, frames);
    return true;
}

/* Mode allege : GPU instantane. Les commandes en file et les operations "occupees" se terminent tout de suite, ce qui supprime les sondages
 * de GPUSTAT et le decoupage du temps en pas de 1-16 cycles. */
static bool machine_drain_gpu(PsxMachine *machine)
{
    PsxGpu *g = &machine->gpu;
    for (unsigned it = 0u; it < 64u; ++it) {
        const size_t pend = g->gp0_fifo_count;
        size_t serviced = 0u;
        if (!pend && !g->gp0_fill_busy && !g->gp0_copy_busy && !g->gp0_rectangle_busy && !g->gp0_triangle_busy &&
            !g->gp0_gouraud_triangle_busy && !g->gp0_textured_triangle_busy) break;
        if (!psx_gpu_advance_cycles_x100(g, (uint64_t)1u << 40)) return false;
        if (pend && !psx_gpu_gp0_service(g, 4096u, &serviced)) return false;
        psx_irq_set_line(&machine->irq, 1u, psx_gpu_irq_output(g));
    }
    return true;
}

/* Mode allege : le temps avance d'une ligne video au plus par pas. HBlank tombe en fin de ligne au lieu de sa position exacte dans la ligne
 * (quelques microsecondes d'ecart), et seules les horloges reellement choisies par les compteurs sont calculees. */
/* Cas courant en ligne : pas de synchronisation, et ni la cible ni le debordement ne sont atteints. */
static inline bool timer_ticks(PsxMachine *machine, unsigned i, PsxTimerClock clock, uint32_t ticks)
{
    PsxTimer *const t = &machine->timers.timer[i];
    if ((t->mode & PSX_TIMER_MODE_SYNC_ENABLE) == 0u) {
        const uint32_t c = t->counter, n = c + ticks;
        if (n < 0x10000u && (c >= t->target || n < t->target)) { t->counter = (uint16_t)n; return true; }
    }
    return psx_machine_timer_advance_clock(machine, i, clock, ticks);
}

static bool machine_advance_lite(PsxMachine *machine, uint32_t cycles)
{
    while (cycles != 0u) {
        const unsigned mode = machine->gpu.display.mode;
        const bool pal = (mode & (1u << 3u)) != 0u;
        const uint32_t line = pal ? 2169u : 2153u;
        const PsxTimer *const t = machine->timers.timer;
        PsxDmaController *const dma = &machine->dma;
        uint32_t step;
        if (!machine->gpu_timing_initialized || machine->gpu_timing_pal != pal || !machine->gpu_mode_generation_initialized ||
            machine->gpu_mode_generation != machine->gpu.display_mode_generation) {
            machine->gpu_scanline_cycle_phase = 0u;
            machine->gpu_clock_phase = 0u;
            machine->gpu_line_clock_count = 0u;
            machine->gpu_dot_divider_phase = 0u;
            machine->gpu_hblank_fired = false;
            machine->gpu_timing_pal = pal;
            machine->gpu_timing_initialized = true;
            machine->gpu_mode_generation = machine->gpu.display_mode_generation;
            machine->gpu_mode_generation_initialized = true;
        }
        step = machine->gpu_scanline_cycle_phase < line ? line - machine->gpu_scanline_cycle_phase : 1u;
        if (step > cycles) step = cycles;
        if (((dma->channel[2].chcr | dma->channel[4].chcr) & (1u << 24u)) != 0u) {
            if ((dma->channel[2].chcr & ((1u << 24u) | (3u << 9u))) == ((1u << 24u) | (1u << 9u)) && step > 16u) step = 16u;
            if ((dma->channel[4].chcr & ((1u << 24u) | (3u << 9u))) == ((1u << 24u) | (1u << 9u)) &&
                dma->spu_request_delay_cycles_remaining != 0u && step > dma->spu_request_delay_cycles_remaining)
                step = dma->spu_request_delay_cycles_remaining;
        }
        /* compteurs : 0 = systeme ou point video, 1 = systeme ou HBlank (en fin de ligne), 2 = systeme ou systeme/8 */
        if (((t[0].mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 1u) == 0u) {
            if (!timer_ticks(machine, 0u, PSX_TIMER_CLOCK_SYSTEM, step)) return false;
        } else {
            static const uint8_t divisors[5] = { 10u, 8u, 5u, 4u, 7u };
            const uint32_t div = divisors[(mode & (1u << 6u)) != 0u ? 4u : (mode & 3u)];
            uint32_t ticks, phase;
            acc_divmod(machine->gpu_clock_phase, step, 11u, 7u * div, &ticks, &phase);      /* horloge GPU = 11/7 de l'horloge systeme */
            machine->gpu_clock_phase = phase;
            if (ticks != 0u && !timer_ticks(machine, 0u, PSX_TIMER_CLOCK_DOT, ticks)) return false;
        }
        if (((t[1].mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 1u) == 0u &&
            !timer_ticks(machine, 1u, PSX_TIMER_CLOCK_SYSTEM, step)) return false;
        if (((t[2].mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 2u) == 0u) {
            if (!timer_ticks(machine, 2u, PSX_TIMER_CLOCK_SYSTEM, step)) return false;
        } else {
            const uint32_t acc = machine->timer2_div8_phase + step;
            machine->timer2_div8_phase = (uint8_t)(acc & 7u);
            if ((acc >> 3) != 0u && !timer_ticks(machine, 2u, PSX_TIMER_CLOCK_SYSTEM_DIV8, acc >> 3)) return false;
        }
        machine->gpu_scanline_cycle_phase += step;
        cycles -= step;

        if (!psx_sio0_advance_cycles(&machine->sio, step)) return false;
        if (psx_sio0_take_irq_event(&machine->sio)) {
            psx_irq_set_line(&machine->irq, 7u, true);
            psx_irq_set_line(&machine->irq, 7u, false);
            psx_machine_refresh_interrupts(machine);
        }
        if (!psx_bus_advance_dma_cycles(&machine->bus, step)) return false;
        if (machine->gpu.gp0_fifo_count != 0u && !machine_drain_gpu(machine)) return false;

        if (machine->gpu_scanline_cycle_phase >= line) {
            PsxGpuVideoState video;
            machine->gpu_scanline_cycle_phase = 0u;
            machine->gpu_line_clock_count = 0u;
            machine->gpu_hblank_fired = false;
            if (!psx_machine_video_advance_scanline(machine, &video)) return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------------------------------------------------
 * Horloge paresseuse. Apres chaque avance complete, machine_quiet calcule combien de cycles peuvent passer sans que rien n'arrive (VBlank, compteur
 * a sa cible, secteur ou reponse du lecteur, son a fabriquer...). Pendant ce temps, avancer l'horloge se reduit a une addition ;
 * machine_lazy_sync rattrape le tout d'un coup, a la prochaine echeance ou au premier registre consulte. */
#define LAZY_MIN 1024u
#define LAZY_MAX 32768u

static uint32_t machine_quiet(const PsxMachine *m)
{
    const PsxDmaController *const dma = &m->dma;
    const PsxCdrom *const cd = &m->cdrom;
    const PsxGpu *const g = &m->gpu;
    const uint32_t line = m->gpu_timing_pal ? 2169u : 2153u;
    uint32_t q = LAZY_MAX;
#define QUIET(v) do { const uint32_t v_ = (v); if (v_ < q) q = v_; } while (0)
    if (((dma->channel[0].chcr | dma->channel[1].chcr | dma->channel[2].chcr | dma->channel[3].chcr | dma->channel[4].chcr | dma->channel[5].chcr |
          dma->channel[6].chcr) & (1u << 24u)) != 0u || dma->active_mask != 0u || dma->chopping_in_progress || m->bus.cdrom_dma_in_progress ||
        m->bus.cdrom_dma_suspended || m->bus.write_queue_count != 0u || m->bus.write_queue_drain_cycles_remaining != 0u || g->gp0_fifo_count != 0u ||
        m->sio.transfer_pending || m->sio.ack_scheduled || m->sio.dsr_cycles_remaining != 0u || cd->int1_due || !m->gpu_timing_initialized) return 0u;
    if (cd->delayed_command_active) QUIET(cd->delayed_command_cycles);
    if (cd->pending_command != 0u) QUIET(cd->command_cycles_remaining);
    if (cd->read_active) {
        const uint32_t period = psx_cdrom_sector_period_cycles(cd);
        if (!(m->lite && cd->cdda_play_active)) QUIET(period > m->cdrom_sector_cycle_phase ? period - m->cdrom_sector_cycle_phase : 0u);
    }
    QUIET((64u - (m->lite_audio_due < 64u ? m->lite_audio_due : 64u)) * 768u - m->spu_audio_cycle_phase);
    {   /* prochaine ligne ou le niveau VBlank ou la trame change */
        const unsigned mode = g->display.mode, now = g->display.video_scanline, y1 = g->display.vertical_start, y2 = g->display.vertical_end;
        unsigned next = (mode & (1u << 5u)) != 0u ? ((mode & (1u << 3u)) != 0u ? 312u : 262u) + (g->display.field_odd ? 1u : 0u)
                                                  : (mode & (1u << 3u)) != 0u ? 314u : 263u;
        if (y1 > now && y1 < next) next = y1;
        if (y2 > now && y2 < next) next = y2;
        if (g->display.video_vblank == (y2 > y1 && now >= y1 && now < y2)) next = now + 1u;       /* le jeu vient de changer le mode : niveau a corriger */
        if (next <= now || m->gpu_scanline_cycle_phase >= line) return 0u;
        QUIET((next - now) * line - m->gpu_scanline_cycle_phase);
    }
    for (unsigned i = 0u; i < 3u; ++i) {
        static const uint8_t divisors[5] = { 10u, 8u, 5u, 4u, 7u };
        const PsxTimer *const t = &m->timers.timer[i];
        const unsigned clock = t->mode >> PSX_TIMER_MODE_CLOCK_SHIFT;
        const uint32_t to_target = (uint16_t)(t->target - t->counter), to_wrap = 0x10000u - t->counter;
        const uint32_t ticks = (to_target == 0u || to_wrap < to_target ? to_wrap : to_target) - 1u;     /* sans evenement */
        if ((t->mode & PSX_TIMER_MODE_SYNC_ENABLE) != 0u) {
            if (i == 0u) return 0u;                                 /* synchronise sur chaque ligne */
            if (!psx_timers_running(&m->timers, i)) continue;       /* 1 : ne change qu'au VBlank, deja un evenement ; 2 : jamais */
        }
        if (i == 0u && (clock & 1u) != 0u) {
            const unsigned mode = g->display.mode;
            QUIET(ticks * 7u * divisors[(mode & (1u << 6u)) != 0u ? 4u : (mode & 3u)] / 11u);
        } else if (i == 1u && (clock & 1u) != 0u) QUIET(ticks * line);
        else if (i == 2u && (clock & 2u) != 0u) QUIET(ticks * 8u);
        else QUIET(ticks);
    }
#undef QUIET
    return q < LAZY_MIN ? 0u : q;
}

static void machine_lazy_sync(void *context)
{
    PsxMachine *const m = context;
    const uint32_t cycles = m->bus.lazy_pending, line = m->gpu_timing_pal ? 2169u : 2153u;
    PsxTimer *const t = m->timers.timer;
    uint32_t phase, lines = 0u, q, r;
    m->bus.lazy_pending = 0u;
    if (cycles == 0u) return;
    phase = m->gpu_scanline_cycle_phase + cycles;
    while (phase >= line) { phase -= line; ++lines; }           /* seize au plus */
    m->gpu_scanline_cycle_phase = phase;
    m->gpu.display.video_scanline += lines;
    if (((t[0].mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 1u) == 0u) t[0].counter = (uint16_t)(t[0].counter + cycles);
    else {
        static const uint8_t divisors[5] = { 10u, 8u, 5u, 4u, 7u };
        const unsigned mode = m->gpu.display.mode;
        acc_divmod(m->gpu_clock_phase, cycles, 11u, 7u * divisors[(mode & (1u << 6u)) != 0u ? 4u : (mode & 3u)], &q, &r);
        m->gpu_clock_phase = r;
        t[0].counter = (uint16_t)(t[0].counter + q);
    }
    if (psx_timers_running(&m->timers, 1u)) t[1].counter = (uint16_t)(t[1].counter + (((t[1].mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 1u) == 0u ? cycles : lines));
    if (((t[2].mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 2u) == 0u) t[2].counter = (uint16_t)(t[2].counter + (psx_timers_running(&m->timers, 2u) ? cycles : 0u));
    else {
        const uint32_t acc = m->timer2_div8_phase + cycles;
        m->timer2_div8_phase = (uint8_t)(acc & 7u);
        if (psx_timers_running(&m->timers, 2u)) t[2].counter = (uint16_t)(t[2].counter + (acc >> 3));
    }
    if (m->cdrom.xa_audio_clock_rate_hz != 0u) psx_cdrom_advance_xa_audio_cycles(&m->cdrom, cycles);
    phase = m->spu_audio_cycle_phase + cycles;
    q = phase / 768u;
    m->spu_audio_cycle_phase = phase - q * 768u;
    m->lite_audio_due += q;
    if (m->cdrom.delayed_command_active || m->cdrom.pending_command != 0u) psx_cdrom_advance_cycles(&m->cdrom, cycles);
    if (m->cdrom.read_active) {
        const uint32_t period = psx_cdrom_sector_period_cycles(&m->cdrom);
        m->cdrom_sector_cycle_phase += cycles;
        if (period != 0u && m->cdrom_sector_cycle_phase > period) m->cdrom_sector_cycle_phase = period;     /* musique : c'est le son qui avance les secteurs */
    }
}

void psx_machine_sync(PsxMachine *machine) { if (machine && machine->bus.lazy_pending != 0u) machine_lazy_sync(machine); }

bool psx_machine_advance_system_cycles(PsxMachine *machine, uint32_t cycles)
{
    if (!machine) return false;
    if (cycles < machine->bus.lazy_quiet) {
        machine->bus.lazy_quiet -= cycles;
        machine->bus.lazy_pending += cycles;
        machine->elapsed_system_cycles += cycles;
        return true;
    }
    if (machine->bus.lazy_pending != 0u) machine_lazy_sync(machine);
    machine->bus.lazy_quiet = 0u;

    /* NTSC and PAL horizontal periods expressed in PS1 master-clock cycles.
     * The GPU currently exposes whole-line timing, so half-line phase is
     * intentionally deferred to the interlace scheduler refinement. */
    machine->bus.dma->direct = machine->lite;
    if (machine->lite && !machine_drain_gpu(machine)) return false;
    uint32_t remaining = cycles;
    if (remaining == 0u &&
        !psx_timers_set_sync_signal(&machine->timers, 1u,
                                    machine->gpu.display.video_vblank))
        return false;

    if (machine->lite) {
        if (!machine_advance_lite(machine, cycles)) return false;
        remaining = 0u;
    }
    while (remaining != 0u) {
        const unsigned mode = machine->gpu.display.mode;
        const bool pal = (mode & (1u << 3u)) != 0u;
        const uint32_t line_period = pal ? 2169u : 2153u;
        static const uint8_t dot_divisors[5] = {10u, 8u, 5u, 4u, 7u};
        const unsigned hres_index = (mode & (1u << 6u)) != 0u ?
                                    4u : (mode & 3u);
        const uint8_t dot_divisor = dot_divisors[hres_index];
        const uint32_t gpu_clocks_per_line = pal ? 3406u : 3413u;
        uint32_t hblank_clock = machine->gpu.display.horizontal_end;
        if (hblank_clock == 0u || hblank_clock > gpu_clocks_per_line)
            hblank_clock = gpu_clocks_per_line;
        if (!machine->gpu_timing_initialized ||
            machine->gpu_timing_pal != pal ||
            !machine->gpu_mode_generation_initialized ||
            machine->gpu_mode_generation !=
                machine->gpu.display_mode_generation) {
            /* GP1(08h) restarts the GPU raster origin even when the new
             * mode value equals the previous one. Re-anchor every fractional
             * clock and horizontal event phase to that new origin. */
            machine->gpu_scanline_cycle_phase = 0u;
            machine->gpu_clock_phase = 0u;
            machine->gpu_line_clock_count = 0u;
            machine->gpu_dot_divider_phase = 0u;
            machine->gpu_hblank_fired = false;
            machine->gpu_timing_pal = pal;
            machine->gpu_timing_initialized = true;
            machine->gpu_mode_generation =
                machine->gpu.display_mode_generation;
            machine->gpu_mode_generation_initialized = true;
        }
        if (machine->gpu_dot_divisor != dot_divisor) {
            machine->gpu_dot_divider_phase = 0u;
            machine->gpu_dot_divisor = dot_divisor;
        }
        if (machine->gpu_scanline_cycle_phase >= line_period) {
            PsxGpuVideoState video;
            machine->gpu_scanline_cycle_phase = 0u;
            machine->gpu_line_clock_count = 0u;
            if (!psx_machine_video_advance_scanline(machine, &video))
                return false;
            continue;
        }
        const uint32_t until_line =
            line_period - machine->gpu_scanline_cycle_phase;
        uint32_t step = remaining < until_line ? remaining : until_line;
        if (!machine->gpu_hblank_fired) {
            if (machine->gpu_line_clock_count >= hblank_clock) {
                /* The current cycle interval advances into the next raster
                 * line; predict that line's VBlank level before its HBlank
                 * edge. The scanline state itself is committed at line end. */
                const unsigned base_lines = pal ? 312u : 262u;
                const bool interlaced =
                    (mode & (1u << 5u)) != 0u &&
                    (mode & (1u << 2u)) != 0u;
                const unsigned lines_per_field = interlaced ?
                    base_lines + (machine->gpu.display.field_odd ? 1u : 0u) :
                    (pal ? 314u : 263u);
                unsigned next_line = machine->gpu.display.video_scanline + 1u;
                if (next_line >= lines_per_field) next_line = 0u;
                const bool next_visible =
                    machine->gpu.display.vertical_end >
                        machine->gpu.display.vertical_start &&
                    next_line >= machine->gpu.display.vertical_start &&
                    next_line < machine->gpu.display.vertical_end;
                if (!psx_timers_set_sync_signal(
                        &machine->timers, 1u, !next_visible))
                    return false;
                if (!psx_machine_timer_advance_clock(
                        machine, 1u, PSX_TIMER_CLOCK_HBLANK, 1u))
                    return false;
                machine->gpu_hblank_fired = true;
            } else {
                /* hblank_clock < 2^16 : tout tient en 32 bits (pas de division 64 bits sur SH4) */
                const uint32_t required_numerator =
                    (uint32_t)hblank_clock * line_period -
                    machine->gpu_clock_phase;
                uint32_t until_hblank =
                    (required_numerator + gpu_clocks_per_line - 1u) /
                    gpu_clocks_per_line;
                if (until_hblank == 0u) until_hblank = 1u;
                if (step > until_hblank) step = until_hblank;
            }
        }

        /* GP0 FIFO words are consumed at GPU-clock service edges. Do not
         * batch several service edges at the end of a large master-clock
         * slice: that would start a newly parsed raster command too late and
         * make its busy interval depend on caller chunking. While GP0 data is
         * queued, refine the scheduler to one master cycle per iteration. */
        if ((psx_gpu_gp0_pending(&machine->gpu) != 0u ||
             ((machine->dma.channel[2].chcr & (1u << 24u)) != 0u &&
              ((machine->dma.channel[2].chcr >> 9u) & 3u) == 1u)) &&
            step > (machine->fast_timing ? 16u : 1u))
            step = machine->fast_timing ? 16u : 1u;

        /* Stop exactly at request-mode DMA re-assertion boundaries. If a
         * caller's large slice crosses the retry deadline, bus arbitration
         * would otherwise happen at the end of that slice and silently lose
         * the cycles after DREQ became ready, making DMA depend on chunking. */
        if ((machine->dma.channel[2].chcr & (1u << 24u)) != 0u &&
            ((machine->dma.channel[2].chcr >> 9u) & 3u) == 1u &&
            machine->dma.gpu_request_delay_cycles_remaining != 0u &&
            step > machine->dma.gpu_request_delay_cycles_remaining)
            step = machine->dma.gpu_request_delay_cycles_remaining;
        if ((machine->dma.channel[4].chcr & (1u << 24u)) != 0u &&
            ((machine->dma.channel[4].chcr >> 9u) & 3u) == 1u &&
            machine->dma.spu_request_delay_cycles_remaining != 0u &&
            step > machine->dma.spu_request_delay_cycles_remaining)
            step = machine->dma.spu_request_delay_cycles_remaining;

        /* The machine commits scanline transitions at the end of each
         * line. During the line itself, drive timer synchronization from
         * the upcoming raster line rather than the previous committed line. */
        if (machine->gpu_scanline_cycle_phase == 0u &&
            machine->gpu_line_clock_count == 0u) {
            /* At the beginning of a freshly committed line (including a
             * GP1 timing reset), use the GPU's current output level. */
            if (!psx_timers_set_sync_signal(
                    &machine->timers, 1u,
                    machine->gpu.display.video_vblank))
                return false;
        } else {
            const unsigned base_lines = pal ? 312u : 262u;
            const bool interlaced =
                (mode & (1u << 5u)) != 0u &&
                (mode & (1u << 2u)) != 0u;
            const unsigned lines_per_field = interlaced ?
                base_lines + (machine->gpu.display.field_odd ? 1u : 0u) :
                (pal ? 314u : 263u);
            unsigned next_line = machine->gpu.display.video_scanline + 1u;
            if (next_line >= lines_per_field) next_line = 0u;
            const bool next_visible =
                machine->gpu.display.vertical_end >
                    machine->gpu.display.vertical_start &&
                next_line >= machine->gpu.display.vertical_start &&
                next_line < machine->gpu.display.vertical_end;
            if (!psx_timers_set_sync_signal(
                    &machine->timers, 1u, !next_visible))
                return false;
        }

        for (unsigned timer = 0u; timer < 3u; ++timer) {
            if (!psx_machine_timer_advance_clock(machine, timer,
                                                  PSX_TIMER_CLOCK_SYSTEM,
                                                  step))
                return false;
        }

        /* Convert master-clock cycles to GPU clocks with a rational
         * per-line ratio. The remainder is retained across CPU instruction
         * slices, then divided by the active horizontal-resolution divisor
         * to produce Timer 0 dot-clock ticks. */
        {
            uint32_t gpu_ticks, gpu_phase_new;
            acc_divmod(machine->gpu_clock_phase, step, (uint32_t)gpu_clocks_per_line, (uint32_t)line_period,
                       &gpu_ticks, &gpu_phase_new);
            machine->gpu_clock_phase = gpu_phase_new;

            /* Deferred raster work advances in PS1 master-clock units.
             * The fill side effect is committed only when its estimated
             * operation time expires; FIFO parsing remains blocked meanwhile.
             */
            if (!psx_gpu_advance_cycles_x100(&machine->gpu,
                                              (uint64_t)step * 100u))
                return false;

            /* Initial GP0 FIFO service model: one accepted word per two GPU
             * clocks. This is a deterministic ingress cadence, not a claim
             * that rasterization itself completes in two clocks. Keep the
             * fractional phase across CPU-sized scheduler slices.
             */
            {
                const uint32_t service_clocks =
                    (uint32_t)machine->gpu_gp0_service_phase + gpu_ticks;
                const size_t service_words = (size_t)(service_clocks / 2u);
                machine->gpu_gp0_service_phase =
                    (uint8_t)(service_clocks % 2u);
                if (service_words != 0u) {
                    size_t serviced = 0u;
                    if (!psx_gpu_gp0_service(&machine->gpu, service_words,
                                             &serviced))
                        return false;
                    psx_irq_set_line(&machine->irq, 1u,
                                     psx_gpu_irq_output(&machine->gpu));
                }
            }
            uint32_t dot_ticks, dot_phase_new;
            acc_divmod(machine->gpu_dot_divider_phase, gpu_ticks, 1u, (uint32_t)dot_divisor, &dot_ticks, &dot_phase_new);
            machine->gpu_dot_divider_phase = (uint8_t)dot_phase_new;
            machine->gpu_line_clock_count += gpu_ticks;
            if (!machine->gpu_hblank_fired &&
                machine->gpu_line_clock_count >= hblank_clock) {
                const unsigned base_lines = pal ? 312u : 262u;
                const bool interlaced =
                    (mode & (1u << 5u)) != 0u &&
                    (mode & (1u << 2u)) != 0u;
                const unsigned lines_per_field = interlaced ?
                    base_lines + (machine->gpu.display.field_odd ? 1u : 0u) :
                    (pal ? 314u : 263u);
                unsigned next_line = machine->gpu.display.video_scanline + 1u;
                if (next_line >= lines_per_field) next_line = 0u;
                const bool next_visible =
                    machine->gpu.display.vertical_end >
                        machine->gpu.display.vertical_start &&
                    next_line >= machine->gpu.display.vertical_start &&
                    next_line < machine->gpu.display.vertical_end;
                if (!psx_timers_set_sync_signal(
                        &machine->timers, 1u, !next_visible) ||
                    !psx_machine_timer_advance_clock(
                        machine, 1u, PSX_TIMER_CLOCK_HBLANK, 1u))
                    return false;
                machine->gpu_hblank_fired = true;
            }
            if (dot_ticks != 0u &&
                !psx_machine_timer_advance_clock(machine, 0u,
                    PSX_TIMER_CLOCK_DOT, dot_ticks))
                return false;
        }

        const uint64_t accumulated =
            (uint64_t)machine->timer2_div8_phase + (uint64_t)step;
        const uint32_t divided_ticks = (uint32_t)(accumulated >> 3);
        machine->timer2_div8_phase = (uint8_t)(accumulated & 7u);
        if (divided_ticks != 0u &&
            !psx_machine_timer_advance_clock(machine, 2u,
                                             PSX_TIMER_CLOCK_SYSTEM_DIV8,
                                             divided_ticks))
            return false;

        machine->gpu_scanline_cycle_phase += step;
        remaining -= step;

        /* SIO0 shifts controller bytes on the PS1 master clock. Its /ACK
         * event is routed to IRQ7 only when the emulated byte has completed. */
        if (!psx_sio0_advance_cycles(&machine->sio, step))
            return false;
        if (psx_sio0_take_irq_event(&machine->sio)) {
            psx_irq_set_line(&machine->irq, 7u, true);
            psx_irq_set_line(&machine->irq, 7u, false);
            psx_machine_refresh_interrupts(machine);
        }

        /* DMA request deadlines share the same scheduler timeline as the
         * GPU, timers and serial port. Advance them per committed slice so
         * endpoint re-arbitration occurs at its actual cycle boundary,
         * rather than after the caller's entire multi-slice advance. */
        if (!psx_bus_advance_dma_cycles(&machine->bus, step))
            return false;

        if (machine->gpu_scanline_cycle_phase >= line_period) {
            PsxGpuVideoState video;
            machine->gpu_scanline_cycle_phase = 0u;
            machine->gpu_line_clock_count = 0u;
            if (!psx_machine_video_advance_scanline(machine, &video))
                return false;
        }
    }

    /* Advance the XA source clock before consuming output frames. This
     * makes due-sample accounting independent of how callers slice cycles. */
    psx_cdrom_advance_xa_audio_cycles(&machine->cdrom, cycles);

    /* The PS1 master clock is 33.8688 MHz; the SPU output cadence is
     * 44.1 kHz (one stereo frame per 768 master-clock cycles). Preserve
     * fractional phase across calls so instruction-sized chunks do not drift.
     */
    {
        uint32_t audio_q, audio_r;
        acc_divmod(machine->spu_audio_cycle_phase, cycles, 1u, 768u, &audio_q, &audio_r);
        const size_t due_frames = (size_t)audio_q;
        machine->spu_audio_cycle_phase = audio_r;
        if (machine->lite) {
            machine->cdrom.cdda_skip_read = machine->audio_muted;
            machine->lite_audio_due += (uint32_t)due_frames;
            while (machine->lite_audio_due >= 64u) {
                if (!machine_render_audio_lite(machine, 64u)) return false;
                machine->lite_audio_due -= 64u;
            }
        } else if (due_frames != 0u) {
            size_t queued = 0u;
            if (!psx_machine_render_audio(machine, due_frames, &queued))
                return false;
        }
    }

    psx_cdrom_advance_cycles(&machine->cdrom, cycles);
    psx_irq_set_line(&machine->irq, 2u,
                     psx_cdrom_irq_output(&machine->cdrom));
    psx_machine_refresh_interrupts(machine);

    if (machine->cdrom.read_active) {
        const uint32_t sector_period =
            psx_cdrom_sector_period_cycles(&machine->cdrom);
        uint64_t phase = (uint64_t)machine->cdrom_sector_cycle_phase +
                         (uint64_t)cycles;
        if (sector_period != 0u && phase >= sector_period)
            phase = sector_period;
        machine->cdrom_sector_cycle_phase = (uint32_t)phase;
        /* CDDA sectors are sample-clocked: after Pause/Resume the
         * remaining PCM frames may be fewer than 588. Advance as soon as
         * that sector is drained instead of waiting a fresh full 1/75 s. */
        const bool cdda_sector_drained =
            machine->cdrom.cdda_play_active &&
            machine->cdrom.cdda_pcm_index >=
                PSX_CDROM_CDDA_SECTOR_FRAMES;
        if (sector_period != 0u &&
            ((machine->cdrom_sector_cycle_phase >= sector_period && !(machine->lite && machine->cdrom.cdda_play_active)) ||
             cdda_sector_drained) &&
            (machine->cdrom.data_count == 0u || machine->cdrom.command_latency_cycles != 0u)) {
            if (psx_machine_cdrom_advance_sector(machine))
                machine->cdrom_sector_cycle_phase = 0u;
            else if (!machine->cdrom.read_active)
                machine->cdrom_sector_cycle_phase = 0u;
        }
    } else {
        machine->cdrom_sector_cycle_phase = 0u;
    }
    machine->elapsed_system_cycles += cycles;
    if (machine->lite) machine->bus.lazy_quiet = machine_quiet(machine);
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

    /* Timer 1 synchronization follows the live VBlank level. Update the
     * gate before the line's HBlank pulse so edge-triggered resets happen
     * at a deterministic point in the raster timeline. */
    if (!psx_timers_set_sync_signal(&machine->timers, 1u, state->vblank))
        return false;

    /* The cycle scheduler may already have emitted HBlank at GP1(06h)'s
     * horizontal end position. Direct scanline advances still receive one
     * pulse here, preserving the public line-stepping API. */
    if (state->hblank_pulse && !machine->gpu_hblank_fired &&
        !psx_machine_timer_advance_clock(machine, 1u,
                                         PSX_TIMER_CLOCK_HBLANK, 1u))
        return false;
    machine->gpu_hblank_fired = false;

    if (machine->gpu.hw) psx_gpu_hw_scanline(&machine->gpu, state->vblank);
    psx_irq_set_line(&machine->irq, 0u, state->vblank);
    psx_machine_refresh_interrupts(machine);
    return true;
}

/* An exception can interrupt the architectural load-delay window while
 * the physical data-bus read is still occupying the bus. Finish that read
 * before entering the handler, and advance every machine device for exactly
 * those remaining cycles. The pending GPR value is retired by exception entry.
 */
static bool psx_machine_drain_cpu_memory_transaction(PsxMachine *machine)
{
    uint32_t remaining;
    if (!machine || !machine->cpu.memory_transaction.active)
        return machine != NULL;

    remaining = machine->cpu.memory_transaction.remaining_cycles;
    psx_cpu_memory_transaction_advance(&machine->cpu.memory_transaction,
                                       remaining);
    return psx_machine_advance_system_cycles(machine, remaining);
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

/* During GPU DMA chopping the R3000A can still execute instructions
 * wholly contained in the on-chip scratchpad. This is deliberately narrower
 * than full cache-hit execution: the instruction fetch and any data operand
 * must both be in scratchpad, and no older external read may be outstanding. */
static bool psx_machine_cpu_can_run_from_scratchpad(const PsxMachine *machine)
{
    uint32_t instruction;
    unsigned op;
    if (!machine || machine->cpu.memory_transaction.active ||
        machine->cpu.pc < PSX_SCRATCH_BASE ||
        machine->cpu.pc >= PSX_SCRATCH_BASE + PSX_SCRATCH_SIZE ||
        !psx_cpu_fetch_instruction(&machine->cpu, &machine->bus,
                                   &instruction))
        return false;

    op = instruction >> 26u;
    switch (op) {
    case 0x20u: case 0x21u: case 0x22u: case 0x23u:
    case 0x24u: case 0x25u: case 0x26u:
    case 0x28u: case 0x29u: case 0x2au: case 0x2bu: case 0x2eu:
    case 0x32u: case 0x3au: {
        const unsigned base_register = (instruction >> 21u) & 31u;
        const int32_t displacement = (int16_t)(instruction & 0xffffu);
        const uint32_t address =
            psx_cpu_read_gpr(&machine->cpu, base_register) +
            (uint32_t)displacement;
        if (address >= PSX_SCRATCH_BASE &&
            address < PSX_SCRATCH_BASE + PSX_SCRATCH_SIZE)
            return true;
        /* KSEG1 is uncached and bypasses the CPU write buffer: it must
         * wait for the external bus instead of entering the queued path.
         * KSEG0 and direct physical/KUSEG RAM addresses may use the queue. */
        {
            const bool kseg1 = address >= 0xa0000000u &&
                               address <= 0xbfffffffu;
            const uint32_t physical =
                (address >= 0x80000000u && address <= 0xbfffffffu)
                    ? (address & 0x1fffffffu) : address;
            if ((op == 0x28u || op == 0x29u || op == 0x2au ||
                 op == 0x2bu || op == 0x2eu || op == 0x3au) &&
                !kseg1 && physical < PSX_RAM_MIRROR_END)
                return machine->bus.write_queue_drain_cycles_remaining == 0u &&
                       !psx_bus_write_queue_full(&machine->bus);
        }
        return false;
    }
    default:
        return true;
    }
}

/* Execute one instruction with the machine's live COP0 register state. */
bool psx_machine_advance_lazy(PsxMachine *machine, uint32_t cycles)
{
    if (machine && machine->defer_advance) { machine->deferred_cycles += cycles; return true; }
    return psx_machine_advance_system_cycles(machine, cycles);
}

bool psx_machine_step(PsxMachine *machine)
{
    if (!machine) return false;
    /* A chopped GPU DMA window owns the external bus. Permit the narrow
     * on-chip scratchpad-only execution case; all external-bus instructions
     * remain stalled until the DMA window has elapsed. */
    if (machine->dma.chopping_in_progress &&
        (machine->dma.chopping_dma_cycles_remaining != 0u ||
         machine->bus.write_queue_drain_cycles_remaining != 0u) &&
        !psx_machine_cpu_can_run_from_scratchpad(machine)) {
        uint32_t stall = machine->bus.write_queue_drain_cycles_remaining;
        if (stall == 0u) {
            stall = machine->dma.chopping_dma_cycles_remaining;
            /* Once the current DMA burst releases RAM, queued stores must
             * flush before an external-bus CPU instruction can proceed. */
            stall += psx_bus_write_queue_drain_cycles(&machine->bus);
        }
        return psx_machine_advance_system_cycles(machine, stall);
    }
    psx_machine_refresh_interrupts(machine);

    /* Interrupts are sampled at instruction boundaries, never between a
     * branch and its delay-slot instruction. The exception entry redirects
     * execution to the selected general exception vector.
     */
    if (!machine->cpu.delay_slot_pending &&
        psx_machine_interrupt_eligible(machine)) {
        uint32_t next = 0u;
        if (!psx_machine_drain_cpu_memory_transaction(machine))
            return false;
        /* Particularite du R3000A : une commande GTE sur laquelle tombe l'interruption s'execute quand meme, alors qu'EPC la designe toujours.
         * Le noyau le sait et la saute au retour ; sans cela le calcul serait perdu (lettres ou morceaux de decor manquants de temps en temps dans Crash 2). */
        if ((machine->cop0_status & 0x40000000u) != 0u && (machine->cpu.pc & 3u) == 0u && psx_bus_read32(&machine->bus, machine->cpu.pc, &next) &&
            (next >> 25u) == 0x25u) {
            psx_gte_advance_cycles(&machine->gte, 255u);
            (void)psx_gte_execute(&machine->gte, next);
        }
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
        if (!psx_machine_advance_lazy(
                machine, psx_cpu_last_step_cycles(cpu)))
            return false;

        if (result == PSX_CPU_STEP_OK) return true;
        /* A full GP0 FIFO stalls the store in place. The instruction PC and
         * architectural state remain unchanged; shared clocks above let the
         * GPU drain a slot before the CPU retries this same instruction. */
        if (result == PSX_CPU_STEP_BUS_WAIT) return true;

        /* Synchronous faults also suspend normal execution. Complete any
         * preceding outstanding data read before the exception handler runs.
         */
        if (!psx_machine_drain_cpu_memory_transaction(machine))
            return false;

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
        for (size_t frame = 0u; frame < chunk; ++frame) {
            int16_t xa_left = 0;
            int16_t xa_right = 0;
            size_t xa_frames_read = 0u;
            uint16_t xa_sample_rate = 0u;
            int16_t mixed_left = 0;
            int16_t mixed_right = 0;

            /* Pull only the source samples needed by the interpolation
             * window. The rational phase accumulator converts either XA
             * rate to 44.1 kHz without floating-point drift.
             */
            if (machine->cdrom.cdda_play_active)
                psx_xa_resampler_reset(&machine->xa_resampler);
            while (!machine->cdrom.cdda_play_active &&
                   psx_xa_resampler_needs_input(&machine->xa_resampler)) {
                if (!psx_cdrom_read_xa_audio_timed(
                        &machine->cdrom, &xa_left, &xa_right, 1u,
                        &xa_frames_read, &xa_sample_rate))
                    return false;
                if (xa_frames_read == 0u) {
                    /* Do not interpolate across an XA underrun. Drop the
                     * incomplete pair so the next arriving sector starts a
                     * fresh interpolation window instead of bridging silence. */
                    if (machine->xa_resampler.have_previous ||
                        machine->xa_resampler.have_next)
                        psx_xa_resampler_reset(&machine->xa_resampler);
                    break;
                }
                /* Non-empty reads carry their segment's rate, including
                 * the final frame. Keep the clock fallback for legacy queues
                 * that do not provide segment metadata. */
                if (xa_sample_rate == 0u)
                    xa_sample_rate = machine->cdrom.xa_audio_clock_rate_hz;
                if (machine->xa_resampler.input_rate_hz != xa_sample_rate &&
                    !psx_xa_resampler_init(&machine->xa_resampler,
                                           xa_sample_rate))
                    return false;
                if (!psx_xa_resampler_push(&machine->xa_resampler,
                                           xa_left, xa_right))
                    return false;
            }
            {
                bool have_cd_audio = false;
                if (machine->cdrom.cdda_play_active) {
                    have_cd_audio = psx_cdrom_read_cdda_sample(
                        &machine->cdrom, &mixed_left, &mixed_right);
                } else {
                    have_cd_audio = psx_xa_resampler_read(
                        &machine->xa_resampler, &mixed_left, &mixed_right);
                }
                if (have_cd_audio &&
                    !psx_spu_push_cd_audio_sample(
                        &machine->spu, mixed_left, mixed_right))
                    return false;
            }
            /* A false return means a valid silent frame, not an error. */
            if (!machine->debug_spu_skip) (void)psx_spu_mix_sample(&machine->spu, &mixed_left,
                                     &mixed_right);
            block[frame * PSX_AUDIO_CHANNEL_COUNT] = mixed_left;
            block[frame * PSX_AUDIO_CHANNEL_COUNT + 1u] = mixed_right;

            if (psx_spu_take_irq_event(&machine->spu)) {
                /* Voice playback can cross IRQA while fetching ADPCM blocks.
                 * Pulse IRQ9 so the interrupt controller latches each event. */
                psx_irq_set_line(&machine->irq, 9u, true);
                psx_irq_set_line(&machine->irq, 9u, false);
                psx_machine_refresh_interrupts(machine);
            }
        }
        queued += psx_audio_buffer_write(&machine->audio_output, block, chunk);
        frame_count -= chunk;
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
