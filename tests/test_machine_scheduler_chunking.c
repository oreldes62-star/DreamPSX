#include "dreampsx/machine.h"

#include <assert.h>
#include <stdlib.h>

typedef struct {
    PsxMachine machine;
    uint8_t *ram;
    uint8_t *bios;
    uint16_t *vram;
} TestMachine;

static void test_machine_create(TestMachine *test)
{
    test->ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    test->bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    test->vram = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));

    assert(test->ram && test->bios && test->vram);
    assert(psx_machine_init(&test->machine,
                            test->ram, PSX_RAM_SIZE,
                            test->bios, PSX_BIOS_SIZE,
                            test->vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));

    /* Exercise the three externally clocked timer paths together:
     * Timer 0 = GPU dot clock, Timer 1 = HBlank, Timer 2 = system / 8. */
    assert(psx_gpu_gp1_write(&test->machine.gpu, 0x08000000u));
    assert(psx_gpu_gp1_write(&test->machine.gpu,
        0x06000000u | (700u << 12u) | 0x400u));
    assert(psx_timers_write16(&test->machine.timers,
        PSX_TIMER_BASE_ADDR + 4u,
        (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_timers_write16(&test->machine.timers,
        PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
        (uint16_t)(2u << PSX_TIMER_MODE_CLOCK_SHIFT)));
    assert(psx_timers_write16(&test->machine.timers,
        PSX_TIMER_BASE_ADDR + 2u * PSX_TIMER_STRIDE + 4u,
        (uint16_t)(3u << PSX_TIMER_MODE_CLOCK_SHIFT)));
}

static void test_machine_destroy(TestMachine *test)
{
    free(test->vram);
    free(test->bios);
    free(test->ram);
}

int main(void)
{
    TestMachine whole;
    TestMachine sliced;
    uint32_t remaining = 10000u;
    static const uint32_t chunks[] = {1u, 17u, 3u, 256u, 89u, 1024u, 7u};

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* A single large advance and irregular CPU-sized slices must describe
     * the same hardware timeline, including all retained fractional phases. */
    assert(psx_machine_advance_system_cycles(&whole.machine, remaining));

    for (size_t i = 0u; remaining != 0u; ++i) {
        uint32_t step = chunks[i % (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > remaining) step = remaining;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        remaining -= step;
    }

    for (unsigned timer = 0u; timer < PSX_TIMER_COUNT; ++timer) {
        assert(whole.machine.timers.timer[timer].counter ==
               sliced.machine.timers.timer[timer].counter);
        assert(whole.machine.timers.timer[timer].mode ==
               sliced.machine.timers.timer[timer].mode);
        assert(whole.machine.timers.timer[timer].irq_fired ==
               sliced.machine.timers.timer[timer].irq_fired);
    }

    assert(whole.machine.gpu.display.video_scanline ==
           sliced.machine.gpu.display.video_scanline);
    assert(whole.machine.gpu.display.video_frame_counter ==
           sliced.machine.gpu.display.video_frame_counter);
    assert(whole.machine.gpu_line_clock_count ==
           sliced.machine.gpu_line_clock_count);
    assert(whole.machine.gpu_scanline_cycle_phase ==
           sliced.machine.gpu_scanline_cycle_phase);
    assert(whole.machine.gpu_clock_phase ==
           sliced.machine.gpu_clock_phase);
    assert(whole.machine.gpu_dot_divider_phase ==
           sliced.machine.gpu_dot_divider_phase);
    assert(whole.machine.timer2_div8_phase ==
           sliced.machine.timer2_div8_phase);
    assert(whole.machine.spu_audio_cycle_phase ==
           sliced.machine.spu_audio_cycle_phase);
    assert(whole.machine.elapsed_system_cycles == 10000u);
    assert(sliced.machine.elapsed_system_cycles == 10000u);

    /* Audio is scheduled on the same master-clock timeline. The two
     * machines must produce the same number of stereo frames regardless
     * of how the elapsed cycles were split across calls. */
    assert(whole.machine.audio_output.frame_count == 13u);
    assert(sliced.machine.audio_output.frame_count == 13u);
    assert(whole.machine.audio_output.dropped_frames == 0u);
    assert(sliced.machine.audio_output.dropped_frames == 0u);
    assert(whole.machine.audio_output.underrun_frames == 0u);
    assert(sliced.machine.audio_output.underrun_frames == 0u);
    for (unsigned sample = 0u; sample < 13u * 2u; ++sample) {
        assert(whole.machine.audio_output.samples[sample] == 0);
        assert(sliced.machine.audio_output.samples[sample] == 0);
        assert(whole.machine.audio_output.samples[sample] ==
               sliced.machine.audio_output.samples[sample]);
    }

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
    return 0;
}
