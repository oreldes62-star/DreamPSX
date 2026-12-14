#include "dreampsx/machine.h"

#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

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

static void test_machine_enable_spu_voice(PsxMachine *machine)
{
    uint8_t block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};

    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
    /* A deterministic positive ADPCM stream makes scheduler drift visible
     * in actual PCM samples, not merely in the silence/output frame count. */
    for (unsigned i = 2u; i < PSX_SPU_ADPCM_BLOCK_BYTES; ++i)
        block[i] = 0x11u;

    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x000u,
                           0x3fffu));
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x002u,
                           0x3fffu));
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x004u,
                           0x1000u));
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x006u,
                           0x0040u));
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x008u,
                           0x000fu));
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
    for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
        const uint16_t word = (uint16_t)(block[i] |
                                ((uint16_t)block[i + 1u] << 8u));
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, word));
    }
    assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));

    /* A second voice uses a separate ADPCM block, a different pitch and
     * asymmetric stereo gain so the test exercises real multi-voice mixing. */
    {
        uint8_t second_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        for (unsigned i = 2u; i < PSX_SPU_ADPCM_BLOCK_BYTES; ++i)
            second_block[i] = 0x22u;

        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x010u,
                               0x2000u));
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x012u,
                               0x1000u));
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x014u,
                               0x1800u));
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x016u,
                               0x0050u));
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR + 0x018u,
                               0x000fu));
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0050u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            const uint16_t word = (uint16_t)(second_block[i] |
                                    ((uint16_t)second_block[i + 1u] << 8u));
            assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&machine->spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0002u));
    }
}

static void test_machine_destroy(TestMachine *test)
{
    free(test->vram);
    free(test->bios);
    free(test->ram);
}

static void test_machine_gp0_fill_busy_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    static const uint32_t chunks[] = {1u, 3u, 2u, 5u, 7u, 11u};
    uint32_t remaining = 100u;
    uint16_t whole_pixel = 0u;
    uint16_t sliced_pixel = 0u;

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* A timed fill followed by E6 proves that the machine scheduler advances
     * raster busy time independently of how master-clock cycles are sliced. */
    for (unsigned i = 0u; i < 2u; ++i) {
        PsxGpu *gpu = i == 0u ? &whole.machine.gpu : &sliced.machine.gpu;
        assert(psx_gpu_gp0_enqueue(gpu, 0x020000ffu));
        assert(psx_gpu_gp0_enqueue(gpu, 64u | (70u << 16u)));
        assert(psx_gpu_gp0_enqueue(gpu, 1u | (1u << 16u)));
        assert(psx_gpu_gp0_enqueue(gpu, 0xe6000001u));
    }

    assert(psx_machine_advance_system_cycles(&whole.machine, 100u));
    for (size_t i = 0u; remaining != 0u; ++i) {
        uint32_t step = chunks[i % (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > remaining) step = remaining;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        remaining -= step;
    }

    assert(!whole.machine.gpu.gp0_fill_busy);
    assert(!sliced.machine.gpu.gp0_fill_busy);
    assert(psx_gpu_gp0_pending(&whole.machine.gpu) == 0u);
    assert(psx_gpu_gp0_pending(&sliced.machine.gpu) == 0u);
    assert(psx_gpu_vram_read(&whole.machine.gpu, 64u, 70u, &whole_pixel));
    assert(psx_gpu_vram_read(&sliced.machine.gpu, 64u, 70u, &sliced_pixel));
    assert(whole_pixel == 0x001fu && sliced_pixel == whole_pixel);
    assert(whole.machine.gpu.force_mask_bit);
    assert(sliced.machine.gpu.force_mask_bit);
    assert(whole.machine.gpu.gp0_busy_cycles_x100 ==
           sliced.machine.gpu.gp0_busy_cycles_x100);
    assert(whole.machine.gpu_gp0_service_phase ==
           sliced.machine.gpu_gp0_service_phase);
    assert(whole.machine.elapsed_system_cycles == 100u);
    assert(sliced.machine.elapsed_system_cycles == 100u);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

static void test_machine_xa_audio_clock_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    uint32_t remaining = 10000u;
    static const uint32_t chunks[] = {1u, 37u, 4093u, 11u, 655u, 8191u};

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* Model a decoded 18.9 kHz XA queue. The scheduler must preserve the
     * rational sample-clock remainder regardless of CPU-cycle slicing. */
    whole.machine.cdrom.xa_audio_clock_rate_hz = 18900u;
    sliced.machine.cdrom.xa_audio_clock_rate_hz = 18900u;
    whole.machine.cdrom.xa_pcm_count = 128u;
    sliced.machine.cdrom.xa_pcm_count = 128u;
    whole.machine.cdrom.xa_pcm_sample_rate = 18900u;
    sliced.machine.cdrom.xa_pcm_sample_rate = 18900u;

    assert(psx_machine_advance_system_cycles(&whole.machine, remaining));
    for (size_t i = 0u; remaining != 0u; ++i) {
        uint32_t step = chunks[i % (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > remaining) step = remaining;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        remaining -= step;
    }

    assert(whole.machine.cdrom.xa_audio_clock_rate_hz == 18900u);
    assert(sliced.machine.cdrom.xa_audio_clock_rate_hz == 18900u);
    assert(whole.machine.cdrom.xa_audio_clock_phase ==
           sliced.machine.cdrom.xa_audio_clock_phase);
    assert(whole.machine.cdrom.xa_audio_due_frames ==
           sliced.machine.cdrom.xa_audio_due_frames);
    assert(whole.machine.cdrom.xa_audio_underrun_frames ==
           sliced.machine.cdrom.xa_audio_underrun_frames);
    assert(whole.machine.cdrom.xa_pcm_count ==
           sliced.machine.cdrom.xa_pcm_count);
    assert(whole.machine.cdrom.xa_audio_due_frames == 0u);
    assert(whole.machine.cdrom.xa_audio_underrun_frames == 0u);
    assert(whole.machine.cdrom.xa_pcm_count == 123u);
    assert(whole.machine.cdrom.xa_audio_clock_phase ==
           (uint64_t)10000u * 18900u % PSX_CDROM_SYSTEM_CLOCK_HZ);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

static void test_machine_xa_resampler_machine_path(void)
{
    TestMachine test;
    int16_t output[16u];
    size_t queued = 0u;
    size_t read_frames;

    test_machine_create(&test);
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
    /* XA input is explicitly enabled for this audible-path regression. */
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
        PSX_SPU_CD_AUDIO_ENABLE));

    test.machine.cdrom.xa_pcm_sample_rate = 18900u;
    test.machine.cdrom.xa_audio_clock_rate_hz = 18900u;
    test.machine.cdrom.xa_pcm_count = 16u;
    test.machine.cdrom.xa_audio_due_frames = 16u;
    for (unsigned i = 0u; i < 16u; ++i) {
        test.machine.cdrom.xa_pcm_left[i] = (int16_t)(i * 1000u);
        test.machine.cdrom.xa_pcm_right[i] = (int16_t)(-(int)i * 1000);
    }

    assert(psx_machine_render_audio(&test.machine, 8u, &queued));
    assert(queued == 8u);
    read_frames = psx_machine_read_audio(&test.machine, output, 8u);
    assert(read_frames == 8u);
    assert(output[0] == 0 && output[1] == 0);
    for (unsigned frame = 1u; frame < 8u; ++frame) {
        assert(output[frame * 2u] > output[(frame - 1u) * 2u]);
        assert(output[frame * 2u + 1u] < output[(frame - 1u) * 2u + 1u]);
    }
    assert(test.machine.cdrom.xa_pcm_count == 11u);
    assert(test.machine.cdrom.xa_audio_due_frames == 11u);
    test_machine_destroy(&test);
}

static void test_machine_xa_underrun_recovery(void)
{
    TestMachine test;
    int16_t output[2u];
    size_t queued = 0u;

    test_machine_create(&test);
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
        PSX_SPU_CD_AUDIO_ENABLE));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));

    test.machine.cdrom.xa_pcm_sample_rate = 18900u;
    test.machine.cdrom.xa_audio_clock_rate_hz = 18900u;
    test.machine.cdrom.xa_pcm_count = 1u;
    test.machine.cdrom.xa_audio_due_frames = 1u;
    test.machine.cdrom.xa_pcm_left[0] = 1200;
    test.machine.cdrom.xa_pcm_right[0] = -1200;

    /* A lone source sample cannot form an interpolation pair. An underrun
     * must discard it rather than interpolate across the later silence. */
    assert(psx_machine_render_audio(&test.machine, 1u, &queued));
    assert(queued == 1u);
    assert(!test.machine.xa_resampler.have_previous);
    assert(test.machine.xa_resampler.input_rate_hz == 0u);
    assert(psx_machine_read_audio(&test.machine, output, 1u) == 1u);
    assert(output[0] == 0 && output[1] == 0);

    test.machine.cdrom.xa_pcm_count = 2u;
    test.machine.cdrom.xa_audio_due_frames = 2u;
    test.machine.cdrom.xa_pcm_left[0] = 2400;
    test.machine.cdrom.xa_pcm_right[0] = -2400;
    test.machine.cdrom.xa_pcm_left[1] = 4800;
    test.machine.cdrom.xa_pcm_right[1] = -4800;
    assert(psx_machine_render_audio(&test.machine, 1u, &queued));
    assert(queued == 1u);
    assert(psx_machine_read_audio(&test.machine, output, 1u) == 1u);
    /* The master-volume register's 0x3fff value is near unity Q15. */
    assert(output[0] > 2300 && output[0] <= 2400);
    assert(output[1] < -2300 && output[1] >= -2400);

    test_machine_destroy(&test);
}

static void test_machine_xa_final_sample_rate(void)
{
    TestMachine test;
    size_t queued = 0u;

    test_machine_create(&test);
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu));
    test.machine.cdrom.xa_pcm_sample_rate = 18900u;
    test.machine.cdrom.xa_audio_clock_rate_hz = 18900u;
    test.machine.cdrom.xa_pcm_count = 2u;
    test.machine.cdrom.xa_audio_due_frames = 2u;
    test.machine.cdrom.xa_pcm_left[0] = 100;
    test.machine.cdrom.xa_pcm_right[0] = -100;
    test.machine.cdrom.xa_pcm_left[1] = 200;
    test.machine.cdrom.xa_pcm_right[1] = -200;

    /* The second read empties the CD queue and reports rate zero; the
     * machine must retain the active XA clock rate for interpolation. */
    assert(psx_machine_render_audio(&test.machine, 1u, &queued));
    assert(queued == 1u);
    assert(test.machine.cdrom.xa_pcm_count == 0u);
    assert(test.machine.xa_resampler.input_rate_hz == 18900u);
    test_machine_destroy(&test);
}

static void test_machine_xa_sample_rate_transition(void)
{
    TestMachine test;
    int16_t output[8u];
    size_t queued = 0u;

    test_machine_create(&test);
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
        PSX_SPU_CD_AUDIO_ENABLE));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&test.machine.spu,
        PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));

    /* Consume an 18.9 kHz pair until the resampler requests another source
     * frame. The next sector then changes to 37.8 kHz. */
    test.machine.cdrom.xa_pcm_sample_rate = 18900u;
    test.machine.cdrom.xa_audio_clock_rate_hz = 18900u;
    test.machine.cdrom.xa_pcm_count = 2u;
    test.machine.cdrom.xa_audio_due_frames = 2u;
    test.machine.cdrom.xa_pcm_left[0] = 10000;
    test.machine.cdrom.xa_pcm_right[0] = -10000;
    test.machine.cdrom.xa_pcm_left[1] = 12000;
    test.machine.cdrom.xa_pcm_right[1] = -12000;

    assert(psx_machine_render_audio(&test.machine, 3u, &queued));
    assert(queued == 3u);
    assert(test.machine.cdrom.xa_pcm_count == 0u);
    assert(test.machine.xa_resampler.input_rate_hz == 18900u);
    assert(test.machine.xa_resampler.have_previous);
    assert(!test.machine.xa_resampler.have_next);

    /* A rate transition must discard the old interpolation endpoint. The
     * first output at the new rate must start from the new sector's sample. */
    test.machine.cdrom.xa_pcm_sample_rate = 37800u;
    test.machine.cdrom.xa_audio_clock_rate_hz = 37800u;
    test.machine.cdrom.xa_pcm_count = 2u;
    test.machine.cdrom.xa_audio_due_frames = 2u;
    test.machine.cdrom.xa_pcm_left[0] = -8000;
    test.machine.cdrom.xa_pcm_right[0] = 8000;
    test.machine.cdrom.xa_pcm_left[1] = 8000;
    test.machine.cdrom.xa_pcm_right[1] = -8000;

    assert(psx_machine_render_audio(&test.machine, 1u, &queued));
    assert(queued == 1u);
    assert(test.machine.xa_resampler.input_rate_hz == 37800u);
    assert(test.machine.xa_resampler.have_previous);
    assert(test.machine.xa_resampler.have_next);
    assert(psx_machine_read_audio(&test.machine, output, 4u) == 4u);
    assert(output[6] < -7500);
    assert(output[7] > 7500);

    test_machine_destroy(&test);
}

static void test_machine_cdrom_pause_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    uint32_t remaining = PSX_CDROM_PAUSE_NORMAL_CYCLES - 1u;
    static const uint32_t chunks[] = {1u, 37u, 4093u, 11u, 655u, 8191u};

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* Issue the same asynchronous Pause command on both CD-ROM controllers. */
    assert(psx_cdrom_write8(&whole.machine.cdrom, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_cdrom_write8(&whole.machine.cdrom, PSX_CDROM_BASE_ADDR + 1u,
                            0x09u));
    assert(psx_cdrom_write8(&sliced.machine.cdrom, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_cdrom_write8(&sliced.machine.cdrom, PSX_CDROM_BASE_ADDR + 1u,
                            0x09u));
    assert(whole.machine.cdrom.pending_command == 0x09u);
    assert(sliced.machine.cdrom.pending_command == 0x09u);

    assert(psx_machine_advance_system_cycles(&whole.machine, remaining));
    for (size_t i = 0u; remaining != 0u; ++i) {
        uint32_t step = chunks[i % (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > remaining) step = remaining;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        remaining -= step;
    }

    /* The completion edge must land on the exact same master-clock cycle. */
    assert(whole.machine.cdrom.command_cycles_remaining == 1u);
    assert(sliced.machine.cdrom.command_cycles_remaining == 1u);
    assert(whole.machine.cdrom.pending_command ==
           sliced.machine.cdrom.pending_command);
    assert(whole.machine.cdrom.interrupt_flags ==
           sliced.machine.cdrom.interrupt_flags);
    assert(whole.machine.irq.source_level == sliced.machine.irq.source_level);
    assert(psx_machine_advance_system_cycles(&whole.machine, 1u));
    assert(psx_machine_advance_system_cycles(&sliced.machine, 1u));
    assert(whole.machine.cdrom.pending_command == 0u);
    assert(sliced.machine.cdrom.pending_command == 0u);
    assert(whole.machine.cdrom.command_cycles_remaining == 0u);
    assert(sliced.machine.cdrom.command_cycles_remaining == 0u);
    assert(whole.machine.cdrom.read_active == sliced.machine.cdrom.read_active);
    assert(whole.machine.cdrom.drive_status == sliced.machine.cdrom.drive_status);
    assert(whole.machine.cdrom.response_count ==
           sliced.machine.cdrom.response_count);
    assert(whole.machine.cdrom.response_head ==
           sliced.machine.cdrom.response_head);
    for (unsigned i = 0u; i < PSX_CDROM_FIFO_CAPACITY; ++i) {
        assert(whole.machine.cdrom.responses[i] ==
               sliced.machine.cdrom.responses[i]);
    }
    assert((whole.machine.cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert((sliced.machine.cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert(whole.machine.irq.source_level == sliced.machine.irq.source_level);
    assert(psx_irq_read_stat(&whole.machine.irq) ==
           psx_irq_read_stat(&sliced.machine.irq));
    assert(whole.machine.elapsed_system_cycles ==
           sliced.machine.elapsed_system_cycles);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

static void test_machine_gp0_fifo_clock_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* A0 upload traverses the machine's shared GPU-clock scheduler. */
    for (unsigned i = 0u; i < 2u; ++i) {
        PsxGpu *gpu = i == 0u ? &whole.machine.gpu : &sliced.machine.gpu;
        assert(psx_gpu_gp0_enqueue(gpu, 0xa0000000u));
        assert(psx_gpu_gp0_enqueue(gpu, 120u | (80u << 16u)));
        assert(psx_gpu_gp0_enqueue(gpu, 2u | (1u << 16u)));
        assert(psx_gpu_gp0_enqueue(gpu, 0x9abc1234u));
        assert(psx_gpu_gp0_pending(gpu) == 4u);
    }

    assert(psx_machine_advance_system_cycles(&whole.machine, 16u));
    assert(psx_machine_advance_system_cycles(&sliced.machine, 5u));
    assert(psx_machine_advance_system_cycles(&sliced.machine, 1u));
    assert(psx_machine_advance_system_cycles(&sliced.machine, 10u));

    assert(psx_gpu_gp0_pending(&whole.machine.gpu) == 0u);
    assert(psx_gpu_gp0_pending(&sliced.machine.gpu) == 0u);
    assert(whole.machine.gpu_gp0_service_phase ==
           sliced.machine.gpu_gp0_service_phase);
    for (unsigned x = 120u; x < 122u; ++x) {
        uint16_t whole_pixel = 0u;
        uint16_t sliced_pixel = 0u;
        assert(psx_gpu_vram_read(&whole.machine.gpu, x, 80u,
                                 &whole_pixel));
        assert(psx_gpu_vram_read(&sliced.machine.gpu, x, 80u,
                                 &sliced_pixel));
        assert(whole_pixel == sliced_pixel);
        assert(whole_pixel == (x == 120u ? 0x1234u : 0x9abcu));
    }

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

static void test_machine_cdrom_dma3_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
    static const uint32_t chunks[] = {
        52u, 4u, 116u, 8u, 244u, 12u, 404u, 20u, 508u, 28u, 524u
    };
    PsxDmaTransferEvent whole_event = {0};
    PsxDmaTransferEvent sliced_event = {0};
    uint32_t whole_chcr = 0u;
    uint32_t sliced_chcr = 0u;

    test_machine_create(&whole);
    test_machine_create(&sliced);
    for (unsigned i = 0u; i < sizeof(iso); ++i)
        iso[i] = (uint8_t)(i * 7u + 3u);

    assert(psx_cdrom_mount_iso(&whole.machine.cdrom, iso, sizeof(iso)));
    assert(psx_cdrom_mount_iso(&sliced.machine.cdrom, iso, sizeof(iso)));

    /* Prepare identical ReadN + data-request state and arm DMA3 through
     * the real machine bus on both independent machine instances. */
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&whole.machine.bus, PSX_CDROM_BASE_ADDR, 0u));

    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&sliced.machine.bus, PSX_CDROM_BASE_ADDR, 0u));

    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_DPCR_ADDR,
                           whole.machine.dma.dpcr | (1u << 15u)));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_DPCR_ADDR,
                           sliced.machine.dma.dpcr | (1u << 15u)));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x30u, 0x300u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x30u, 0x300u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x34u, 512u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x34u, 512u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                           (1u << 24u) | (1u << 28u)));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                           (1u << 24u) | (1u << 28u)));

    assert(psx_dma_cdrom_words_transferred(&whole.machine.dma) == 32u);
    assert(psx_dma_cdrom_words_transferred(&sliced.machine.dma) == 32u);
    assert(whole.machine.cdrom.data_count ==
           sliced.machine.cdrom.data_count);

    /* Same 1920 master cycles: one uninterrupted interval versus irregular
     * slices. This exercises the complete machine scheduler, not just bus DMA. */
    assert(psx_machine_advance_system_cycles(&whole.machine, 1920u));
    {
        uint32_t advanced = 0u;
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
            assert(psx_machine_advance_system_cycles(
                &sliced.machine, chunks[i]));
            advanced += chunks[i];
        }
        assert(advanced == 1920u);
    }

    assert(memcmp(whole.ram, sliced.ram, PSX_RAM_SIZE) == 0);
    assert(whole.machine.cdrom.data_count == sliced.machine.cdrom.data_count);
    assert(whole.machine.cdrom.data_index == sliced.machine.cdrom.data_index);
    assert(memcmp(whole.machine.cdrom.sector_data,
                  sliced.machine.cdrom.sector_data,
                  sizeof(whole.machine.cdrom.sector_data)) == 0);
    assert(whole.machine.dma.channel[3].madr ==
           sliced.machine.dma.channel[3].madr);
    assert(whole.machine.dma.channel[3].bcr ==
           sliced.machine.dma.channel[3].bcr);
    assert(whole.machine.dma.channel[3].chcr ==
           sliced.machine.dma.channel[3].chcr);
    assert(psx_dma_cdrom_words_transferred(&whole.machine.dma) == 512u);
    assert(psx_dma_cdrom_words_transferred(&sliced.machine.dma) == 512u);
    assert(psx_dma_active_mask(&whole.machine.dma) ==
           psx_dma_active_mask(&sliced.machine.dma));
    assert(psx_dma_queued_mask(&whole.machine.dma) ==
           psx_dma_queued_mask(&sliced.machine.dma));
    assert(whole.machine.dma.dicr == sliced.machine.dma.dicr);
    assert(whole.machine.irq.source_level == sliced.machine.irq.source_level);
    assert(psx_bus_read32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                          &whole_chcr));
    assert(psx_bus_read32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                          &sliced_chcr));
    assert(whole_chcr == sliced_chcr);
    assert(psx_dma_last_transfer_event(&whole.machine.dma, &whole_event));
    assert(psx_dma_last_transfer_event(&sliced.machine.dma, &sliced_event));
    assert(whole_event.channel == 3u && sliced_event.channel == 3u);
    assert(whole_event.payload_words == 512u);
    assert(sliced_event.payload_words == 512u);
    assert(whole_event.completed && sliced_event.completed);
    assert(whole.machine.elapsed_system_cycles == 1920u);
    assert(sliced.machine.elapsed_system_cycles == 1920u);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

static void test_machine_gpu_dma_request_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    PsxDmaTransferEvent whole_event = {0};
    PsxDmaTransferEvent sliced_event = {0};
    static const uint32_t chunks[] = {3u, 5u, 17u, 1u, 64u, 9u, 127u};
    uint32_t advanced = 0u;

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* A real channel-2 request DMA feeds GP0 while the machine scheduler
     * drains the GPU FIFO. Compare one clock interval with irregular slices
     * across the DMA re-request delay boundaries. */
    for (unsigned i = 0u; i < 32u; ++i) {
        const uint32_t word = 0u; /* GP0 NOP: deterministic one-word command. */
        assert(psx_memory_write32(&whole.machine.memory, 0x400u + i * 4u,
                                  word));
        assert(psx_memory_write32(&sliced.machine.memory, 0x400u + i * 4u,
                                  word));
    }

    /* GP1(04h)=2 selects CPU-to-GP0 DMA; without this endpoint direction
     * the request-mode channel correctly refuses the transfer. */
    assert(psx_bus_write32(&whole.machine.bus, 0x1f801814u, 0x04000002u));
    assert(psx_bus_write32(&sliced.machine.bus, 0x1f801814u, 0x04000002u));

    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_DPCR_ADDR,
                           whole.machine.dma.dpcr | (1u << 11u)));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_DPCR_ADDR,
                           sliced.machine.dma.dpcr | (1u << 11u)));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x20u,
                           0x400u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x20u,
                           0x400u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x24u,
                           0x00010020u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x24u,
                           0x00010020u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x28u,
                           (1u << 24u) | (1u << 9u) | 1u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x28u,
                           (1u << 24u) | (1u << 9u) | 1u));

    assert(psx_dma_request_words_transferred(&whole.machine.dma) == 16u);
    assert(psx_dma_request_words_transferred(&sliced.machine.dma) == 16u);
    assert(whole.machine.dma.gpu_request_delay_cycles_remaining ==
           PSX_DMA_GPU_REQUEST_RETRY_CYCLES);
    assert(sliced.machine.dma.gpu_request_delay_cycles_remaining ==
           PSX_DMA_GPU_REQUEST_RETRY_CYCLES);

    assert(psx_machine_advance_system_cycles(&whole.machine, 512u));
    while (advanced < 512u) {
        uint32_t step = chunks[(advanced / 3u) %
            (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > 512u - advanced) step = 512u - advanced;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        advanced += step;
    }

    assert(whole.machine.dma.channel[2].madr ==
           sliced.machine.dma.channel[2].madr);
    assert(whole.machine.dma.channel[2].bcr ==
           sliced.machine.dma.channel[2].bcr);
    assert(whole.machine.dma.channel[2].chcr ==
           sliced.machine.dma.channel[2].chcr);
    assert(psx_dma_request_words_transferred(&whole.machine.dma) == 32u);
    assert(psx_dma_request_words_transferred(&sliced.machine.dma) == 32u);
    assert(psx_dma_active_mask(&whole.machine.dma) == 0u);
    assert(psx_dma_active_mask(&sliced.machine.dma) == 0u);
    assert(psx_dma_queued_mask(&whole.machine.dma) == 0u);
    assert(psx_dma_queued_mask(&sliced.machine.dma) == 0u);
    if (psx_gpu_gp0_pending(&whole.machine.gpu) !=
        psx_gpu_gp0_pending(&sliced.machine.gpu)) {
        fprintf(stderr,
                "GPU DMA chunk mismatch: whole_pending=%zu sliced_pending=%zu "
                "whole_fifo=%u sliced_fifo=%u whole_service=%u sliced_service=%u "
                "whole_dma_words=%llu sliced_dma_words=%llu "
                "whole_delay=%u sliced_delay=%u\\n",
                psx_gpu_gp0_pending(&whole.machine.gpu),
                psx_gpu_gp0_pending(&sliced.machine.gpu),
                whole.machine.gpu.gp0_fifo_count,
                sliced.machine.gpu.gp0_fifo_count,
                whole.machine.gpu_gp0_service_phase,
                sliced.machine.gpu_gp0_service_phase,
                (unsigned long long)psx_dma_request_words_transferred(
                    &whole.machine.dma),
                (unsigned long long)psx_dma_request_words_transferred(
                    &sliced.machine.dma),
                whole.machine.dma.gpu_request_delay_cycles_remaining,
                sliced.machine.dma.gpu_request_delay_cycles_remaining);
    }
    assert(psx_gpu_gp0_pending(&whole.machine.gpu) ==
           psx_gpu_gp0_pending(&sliced.machine.gpu));
    assert(psx_gpu_gp0_pending(&whole.machine.gpu) == 0u);
    assert(whole.machine.gpu_gp0_service_phase ==
           sliced.machine.gpu_gp0_service_phase);
    assert(whole.machine.dma.dicr == sliced.machine.dma.dicr);
    assert(whole.machine.irq.source_level == sliced.machine.irq.source_level);
    assert(psx_dma_last_transfer_event(&whole.machine.dma, &whole_event));
    assert(psx_dma_last_transfer_event(&sliced.machine.dma, &sliced_event));
    assert(whole_event.channel == 2u && sliced_event.channel == 2u);
    /* Transfer events describe the final endpoint attempt, which carries
    /* The scheduler may split the final FIFO service into smaller quanta;
     * compare whole and sliced execution rather than assuming a 16-word event. */
    assert(whole_event.payload_words == sliced_event.payload_words);
    assert(whole_event.payload_words > 0u &&
           whole_event.payload_words <= PSX_DMA_GPU_REQUEST_WINDOW_WORDS);
    assert(whole_event.completed && sliced_event.completed);
    assert(whole.machine.elapsed_system_cycles == 512u);
    assert(sliced.machine.elapsed_system_cycles == 512u);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

static void test_machine_spu_dma_request_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    PsxDmaTransferEvent whole_event = {0};
    PsxDmaTransferEvent sliced_event = {0};
    static const uint32_t chunks[] = {7u, 1u, 31u, 3u, 127u, 19u, 5u};
    uint32_t advanced = 0u;
    const uint32_t total_cycles = 1200u;

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* Fill two SPU DMA FIFO blocks with a deterministic RAM pattern. The
     * second request can only proceed after the first 32-halfword FIFO block
     * has been committed to SPU RAM at the endpoint's re-request boundary. */
    for (unsigned i = 0u; i < 32u; ++i) {
        const uint32_t word = 0x51000000u | (i * 0x00010101u) | i;
        assert(psx_memory_write32(&whole.machine.memory, 0x800u + i * 4u,
                                  word));
        assert(psx_memory_write32(&sliced.machine.memory, 0x800u + i * 4u,
                                  word));
    }

    assert(psx_bus_write16(&whole.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
    assert(psx_bus_write16(&sliced.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
    assert(psx_bus_write16(&whole.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET, 0x0020u));
    assert(psx_bus_write16(&sliced.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET, 0x0020u));

    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_DPCR_ADDR,
                           whole.machine.dma.dpcr | (1u << 19u)));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_DPCR_ADDR,
                           sliced.machine.dma.dpcr | (1u << 19u)));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x800u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x800u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                           0x00020010u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                           0x00020010u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           (1u << 24u) | (1u << 9u) | 1u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           (1u << 24u) | (1u << 9u) | 1u));

    assert(psx_dma_request_words_transferred(&whole.machine.dma) == 16u);
    assert(psx_dma_request_words_transferred(&sliced.machine.dma) == 16u);
    assert(whole.machine.dma.spu_request_delay_cycles_remaining ==
           PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
    assert(sliced.machine.dma.spu_request_delay_cycles_remaining ==
           PSX_DMA_SPU_REQUEST_RETRY_CYCLES);

    assert(psx_machine_advance_system_cycles(&whole.machine, total_cycles));
    while (advanced < total_cycles) {
        uint32_t step = chunks[(advanced / 7u) %
            (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > total_cycles - advanced) step = total_cycles - advanced;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        advanced += step;
    }

    assert(whole.machine.dma.channel[4].madr ==
           sliced.machine.dma.channel[4].madr);
    assert(whole.machine.dma.channel[4].bcr ==
           sliced.machine.dma.channel[4].bcr);
    assert(whole.machine.dma.channel[4].chcr ==
           sliced.machine.dma.channel[4].chcr);
    assert(psx_dma_request_words_transferred(&whole.machine.dma) == 32u);
    assert(psx_dma_request_words_transferred(&sliced.machine.dma) == 32u);
    assert(psx_dma_active_mask(&whole.machine.dma) == 0u);
    assert(psx_dma_active_mask(&sliced.machine.dma) == 0u);
    assert(psx_dma_queued_mask(&whole.machine.dma) == 0u);
    assert(psx_dma_queued_mask(&sliced.machine.dma) == 0u);

    assert(whole.machine.spu.transfer_address ==
           sliced.machine.spu.transfer_address);
    assert(whole.machine.spu.fifo_count == sliced.machine.spu.fifo_count);
    assert(memcmp(whole.machine.spu.fifo, sliced.machine.spu.fifo,
                  sizeof(whole.machine.spu.fifo)) == 0);
    assert(memcmp(whole.machine.spu.ram + 0x800u,
                  sliced.machine.spu.ram + 0x800u, 64u) == 0);
    assert(whole.machine.spu.fifo_count == PSX_SPU_FIFO_CAPACITY);
    assert(whole.machine.dma.dicr == sliced.machine.dma.dicr);
    assert(whole.machine.irq.source_level == sliced.machine.irq.source_level);
    assert(whole.machine.dma.spu_request_delay_cycles_remaining ==
           sliced.machine.dma.spu_request_delay_cycles_remaining);
    assert(psx_dma_last_transfer_event(&whole.machine.dma, &whole_event));
    assert(psx_dma_last_transfer_event(&sliced.machine.dma, &sliced_event));
    assert(whole_event.channel == 4u && sliced_event.channel == 4u);
    /* Request FIFO service may split the final block into smaller
     * quanta; whole and sliced clocks must report the same final event. */
    assert(whole_event.payload_words == sliced_event.payload_words);
    assert(whole_event.payload_words > 0u &&
           whole_event.payload_words <= 32u);
    assert(whole_event.completed && sliced_event.completed);
    assert(whole.machine.elapsed_system_cycles == total_cycles);
    assert(sliced.machine.elapsed_system_cycles == total_cycles);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}


static void test_machine_spu_dma_read_request_chunking(void)
{
    TestMachine whole;
    TestMachine sliced;
    PsxDmaTransferEvent whole_event = {0};
    PsxDmaTransferEvent sliced_event = {0};
    static const uint32_t chunks[] = {7u, 1u, 31u, 3u, 127u, 19u, 5u};
    uint32_t advanced = 0u;
    const uint32_t total_cycles = 1200u;

    test_machine_create(&whole);
    test_machine_create(&sliced);

    /* SPU-to-RAM request DMA drains two deterministic 32-halfword output
     * FIFO blocks. This is the reverse direction of the write-request test. */
    for (unsigned i = 0u; i < 128u; ++i) {
        const uint8_t value = (uint8_t)(0x31u + i * 13u);
        whole.machine.spu.ram[0x0100u + i] = value;
        sliced.machine.spu.ram[0x0100u + i] = value;
    }

    assert(psx_bus_write16(&whole.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    assert(psx_bus_write16(&sliced.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    assert(psx_bus_write16(&whole.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET, 0x0030u));
    assert(psx_bus_write16(&sliced.machine.bus,
        PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET, 0x0030u));

    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_DPCR_ADDR,
                           whole.machine.dma.dpcr | (1u << 19u)));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_DPCR_ADDR,
                           sliced.machine.dma.dpcr | (1u << 19u)));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x900u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x900u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                           0x00020010u));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                           0x00020010u));
    assert(psx_bus_write32(&whole.machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           (1u << 24u) | (1u << 9u)));
    assert(psx_bus_write32(&sliced.machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           (1u << 24u) | (1u << 9u)));

    assert(psx_dma_request_words_transferred(&whole.machine.dma) == 16u);
    assert(psx_dma_request_words_transferred(&sliced.machine.dma) == 16u);
    assert(whole.machine.dma.spu_request_delay_cycles_remaining ==
           PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
    assert(sliced.machine.dma.spu_request_delay_cycles_remaining ==
           PSX_DMA_SPU_REQUEST_RETRY_CYCLES);

    assert(psx_machine_advance_system_cycles(&whole.machine, total_cycles));
    while (advanced < total_cycles) {
        uint32_t step = chunks[(advanced / 7u) %
            (sizeof(chunks) / sizeof(chunks[0]))];
        if (step > total_cycles - advanced) step = total_cycles - advanced;
        assert(psx_machine_advance_system_cycles(&sliced.machine, step));
        advanced += step;
    }

    assert(whole.machine.dma.channel[4].madr ==
           sliced.machine.dma.channel[4].madr);
    assert(whole.machine.dma.channel[4].bcr ==
           sliced.machine.dma.channel[4].bcr);
    assert(whole.machine.dma.channel[4].chcr ==
           sliced.machine.dma.channel[4].chcr);
    assert(psx_dma_request_words_transferred(&whole.machine.dma) == 32u);
    assert(psx_dma_request_words_transferred(&sliced.machine.dma) == 32u);
    assert(psx_dma_active_mask(&whole.machine.dma) == 0u);
    assert(psx_dma_active_mask(&sliced.machine.dma) == 0u);
    assert(psx_dma_queued_mask(&whole.machine.dma) == 0u);
    assert(psx_dma_queued_mask(&sliced.machine.dma) == 0u);

    assert(memcmp(whole.ram + 0x900u, sliced.ram + 0x900u, 128u) == 0);
    for (unsigned i = 0u; i < 128u; ++i)
        assert(whole.ram[0x900u + i] == whole.machine.spu.ram[0x0100u + i]);
    assert(whole.machine.spu.transfer_address ==
           sliced.machine.spu.transfer_address);
    assert(whole.machine.spu.fifo_count == sliced.machine.spu.fifo_count);
    assert(whole.machine.spu.fifo_count == 0u);
    assert(whole.machine.dma.dicr == sliced.machine.dma.dicr);
    assert(whole.machine.irq.source_level == sliced.machine.irq.source_level);
    assert(whole.machine.dma.spu_request_delay_cycles_remaining ==
           sliced.machine.dma.spu_request_delay_cycles_remaining);
    assert(psx_dma_last_transfer_event(&whole.machine.dma, &whole_event));
    assert(psx_dma_last_transfer_event(&sliced.machine.dma, &sliced_event));
    assert(whole_event.channel == 4u && sliced_event.channel == 4u);
    /* The final event describes the last FIFO-sized service quantum; the
     * cumulative request counter above verifies all 32 words were moved. */
    assert(whole_event.payload_words == sliced_event.payload_words);
    assert(whole_event.payload_words > 0u &&
           whole_event.payload_words <= PSX_SPU_FIFO_CAPACITY / 2u);
    assert(whole_event.completed && sliced_event.completed);
    assert(whole.machine.elapsed_system_cycles == total_cycles);
    assert(sliced.machine.elapsed_system_cycles == total_cycles);

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
}

int main(void)
{
    TestMachine whole;
    TestMachine sliced;
    uint32_t remaining = 10000u;
    static const uint32_t chunks[] = {1u, 17u, 3u, 256u, 89u, 1024u, 7u};

    test_machine_gp0_fifo_clock_chunking();
    test_machine_gpu_dma_request_chunking();
    test_machine_spu_dma_request_chunking();
    test_machine_spu_dma_read_request_chunking();
    test_machine_cdrom_dma3_chunking();
    test_machine_create(&whole);
    test_machine_create(&sliced);
    test_machine_enable_spu_voice(&whole.machine);
    test_machine_enable_spu_voice(&sliced.machine);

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
    {
        bool non_silent = false;
        for (unsigned sample = 0u; sample < 13u * 2u; ++sample) {
            assert(whole.machine.audio_output.samples[sample] ==
                   sliced.machine.audio_output.samples[sample]);
            if (whole.machine.audio_output.samples[sample] != 0)
                non_silent = true;
        }
        assert(non_silent);
        assert(psx_spu_active_voice_mask(&whole.machine.spu) == 0x00000003u);
        assert(psx_spu_active_voice_mask(&sliced.machine.spu) == 0x00000003u);
        for (unsigned voice = 0u; voice < 2u; ++voice) {
            assert(whole.machine.spu.voices[voice].sample_index ==
                   sliced.machine.spu.voices[voice].sample_index);
            assert(whole.machine.spu.voices[voice].pitch_phase ==
                   sliced.machine.spu.voices[voice].pitch_phase);
            assert(whole.machine.spu.voices[voice].envelope_level ==
                   sliced.machine.spu.voices[voice].envelope_level);
            assert(whole.machine.spu.voices[voice].playback_address ==
                   sliced.machine.spu.voices[voice].playback_address);
        }
        assert(whole.machine.spu.voices[0].pitch !=
               whole.machine.spu.voices[1].pitch);
        assert(whole.machine.spu.voices[0].volume_left !=
               whole.machine.spu.voices[1].volume_left);
        assert(whole.machine.spu.voices[1].volume_left !=
               whole.machine.spu.voices[1].volume_right);
    }

    test_machine_destroy(&sliced);
    test_machine_destroy(&whole);
    test_machine_cdrom_pause_chunking();
    test_machine_xa_resampler_machine_path();
    test_machine_xa_underrun_recovery();
    test_machine_xa_sample_rate_transition();
    test_machine_xa_final_sample_rate();
    test_machine_xa_audio_clock_chunking();
    test_machine_gp0_fill_busy_chunking();
    return 0;
}
