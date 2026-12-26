#ifndef DREAMPSX_MACHINE_H
#define DREAMPSX_MACHINE_H

#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/bus.h"
#include "dreampsx/cop0.h"
#include "dreampsx/cpu.h"
#include "dreampsx/irq.h"
#include "dreampsx/gte.h"
#include "dreampsx/gpu.h"
#include "dreampsx/memory.h"
#include "dreampsx/timers.h"
#include "dreampsx/dma.h"
#include "dreampsx/cdrom.h"
#include "dreampsx/spu.h"
#include "dreampsx/sio.h"
#include "dreampsx/audio_buffer.h"
#include "dreampsx/boot_config.h"
#include "dreampsx/xa_resampler.h"

typedef struct {
    PsxIrqController irq;
    PsxMemory memory;
    PsxBus bus;
    PsxCpu cpu;
    PsxGte gte;
    PsxGpu gpu;
    PsxTimers timers;
    PsxDmaController dma;
    PsxCdrom cdrom;
    PsxSpu spu;
    PsxSio0 sio;
    PsxMdec mdec;
    PsxAudioBuffer audio_output;
    uint8_t timer2_div8_phase;
    uint8_t gpu_dot_divider_phase;
    uint8_t gpu_gp0_service_phase;
    uint8_t gpu_dot_divisor;
    uint32_t gpu_line_clock_count;
    bool gpu_hblank_fired;
    bool gpu_timing_initialized;
    bool gpu_timing_pal;
    bool gpu_mode_generation_initialized;
    uint32_t gpu_mode_generation;
    uint32_t gpu_clock_phase;
    uint32_t gpu_scanline_cycle_phase;
    uint32_t cdrom_sector_cycle_phase;
    uint32_t spu_audio_cycle_phase;
    PsxXaResampler xa_resampler;
    uint64_t elapsed_system_cycles;
    uint32_t deferred_cycles;   /* temps CPU pas encore applique aux peripheriques (mode JIT) */
    bool defer_advance;
    bool lite;                  /* mode allege (facon Bleemcast) : GPU instantanee, timing simplifie */
    bool audio_muted;           /* mode allege : la sortie audio est arretee, inutile de fabriquer le son */
    uint32_t lite_audio_due;    /* mode allege : trames audio dues, regroupees par blocs */
    bool debug_noadv;           /* experience : ne pas faire avancer les peripheriques */
    bool debug_spu_skip;        /* experience : ne pas mixer le SPU */
    bool fast_timing;           /* vitesse avant exactitude : pas de 16 cycles au lieu de 1 pendant les transferts GPU */
    uint32_t cop0_status;
    uint32_t cop0_cause;
    uint32_t cop0_epc;
    uint32_t cop0_badvaddr;
} PsxMachine;

/* Load SYSTEM.CNF's PS-X EXE and initialize CPU entry, GP and SP. */
bool psx_machine_boot_from_iso(PsxMachine *machine, const PsxIso9660 *iso,
                               PsxBootConfig *config);
bool psx_machine_boot_from_disc(PsxMachine *machine, const uint8_t *image,
                                size_t image_size, PsxBootConfig *config);
bool psx_machine_boot_from_cue(PsxMachine *machine, const char *cue_text,
                               size_t cue_size, const uint8_t *bin_data,
                               size_t bin_size, PsxBootConfig *config);
/* Boot SYSTEM.CNF directly from a single-track BIN without a CUE sheet. */
bool psx_machine_boot_from_bin_reader(
    PsxMachine *machine, size_t source_size, PsxDiscReadAt read_at,
    void *read_context, PsxBootConfig *config);
bool psx_machine_boot_from_cue_reader(
    PsxMachine *machine, const char *cue_text, size_t cue_size,
    size_t source_size, PsxDiscReadAt read_at, void *read_context,
    PsxBootConfig *config);
bool psx_machine_init(PsxMachine *machine,
                      uint8_t *ram, size_t ram_size,
                      const uint8_t *bios, size_t bios_size,
                      uint16_t *gpu_vram, size_t gpu_vram_pixels);
void psx_machine_reset(PsxMachine *machine);
/* Applique le temps ecoule que l'horloge paresseuse (mode allege) garde de cote. */
void psx_machine_sync(PsxMachine *machine);
void psx_machine_refresh_interrupts(PsxMachine *machine);
bool psx_machine_interrupt_eligible(const PsxMachine *machine);
/* Advance one GPU scanline, route HBlank to Timer1 and VBlank to IRQ0. */
bool psx_machine_timer_advance_clock(PsxMachine *machine, unsigned timer,
                                     PsxTimerClock clock, uint32_t ticks);
/* Advance shared system cycles, including GPU raster and dot-clock timers. */
bool psx_machine_advance_system_cycles(PsxMachine *machine, uint32_t cycles);
/* comme ci-dessus, mais si machine->defer_advance : accumule dans deferred_cycles (applique plus tard par l'appelant) */
bool psx_machine_advance_lazy(PsxMachine *machine, uint32_t cycles);
bool psx_machine_cdrom_advance_sector(PsxMachine *machine);
bool psx_machine_video_advance_scanline(PsxMachine *machine,
                                        PsxGpuVideoState *state);
bool psx_machine_step(PsxMachine *machine);
bool psx_machine_render_audio(PsxMachine *machine, size_t frame_count,
                              size_t *frames_queued);
size_t psx_machine_read_audio(PsxMachine *machine, int16_t *interleaved_stereo,
                              size_t frame_capacity);
void psx_machine_raise_exception(PsxMachine *machine, PsxExceptionCode code,
                                 uint32_t badvaddr, bool in_delay_slot,
                                 uint32_t branch_pc);

#endif
