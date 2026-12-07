#include "dreampsx/spu.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    PsxSpu spu;
    uint16_t value;
    uint8_t byte;
    uint8_t adpcm_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
    int16_t adpcm_samples[PSX_SPU_ADPCM_BLOCK_SAMPLES];
    PsxSpuAdpcmState adpcm_state;
    uint8_t adpcm_flags = 0u;
    int16_t voice_sample = 0;
    int16_t rendered_sample = 0;
    int16_t mixed_left = 0;
    int16_t mixed_right = 0;
    int16_t pcm_block[128] = {0};
    size_t pcm_frames = 0u;

    psx_spu_adpcm_reset(&adpcm_state);
    adpcm_block[1] = 0x05u;
    adpcm_block[2] = 0x71u; /* low nibble +1, high nibble +7 */
    adpcm_block[3] = 0x0fu; /* low nibble -1, high nibble zero */
    assert(psx_spu_adpcm_decode_block(&adpcm_state, adpcm_block,
                                      adpcm_samples, &adpcm_flags));
    assert(adpcm_flags == 0x05u);
    assert(adpcm_samples[0] == 4096);
    assert(adpcm_samples[1] == 28672);
    assert(adpcm_samples[2] == -4096);
    assert(adpcm_samples[3] == 0);
    assert(adpcm_state.history_1 == 0);
    assert(adpcm_state.history_2 == 0);

    /* Invalid filter/shift headers fail without changing decoder history. */
    {
        PsxSpuAdpcmState before = adpcm_state;
        adpcm_block[0] = 0x50u;
        assert(!psx_spu_adpcm_decode_block(&adpcm_state, adpcm_block,
                                           adpcm_samples, &adpcm_flags));
        assert(adpcm_state.history_1 == before.history_1);
        assert(adpcm_state.history_2 == before.history_2);
        adpcm_block[0] = 0x0du;
        assert(!psx_spu_adpcm_decode_block(&adpcm_state, adpcm_block,
                                           adpcm_samples, &adpcm_flags));
        assert(adpcm_state.history_1 == before.history_1);
        assert(adpcm_state.history_2 == before.history_2);
        adpcm_block[0] = 0u;
    }

    /* Predictor history must carry across consecutive ADPCM blocks.
     * A zero-nibble filter-1 block therefore starts with a non-zero
     * predicted sample after a filter-0 block containing +1 nibbles. */
    {
        uint8_t first_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        uint8_t second_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        int16_t first_samples[PSX_SPU_ADPCM_BLOCK_SAMPLES];
        int16_t second_samples[PSX_SPU_ADPCM_BLOCK_SAMPLES];
        int16_t reset_samples[PSX_SPU_ADPCM_BLOCK_SAMPLES];
        PsxSpuAdpcmState continued_state;
        PsxSpuAdpcmState reset_state;

        first_block[0] = 0x00u; /* filter 0, shift 0 */
        for (unsigned i = 2u; i < PSX_SPU_ADPCM_BLOCK_BYTES; ++i)
            first_block[i] = 0x11u;
        second_block[0] = 0x10u; /* filter 1, shift 0; all residuals zero */
        psx_spu_adpcm_reset(&continued_state);
        psx_spu_adpcm_reset(&reset_state);
        assert(psx_spu_adpcm_decode_block(&continued_state, first_block,
                                          first_samples, NULL));
        assert(first_samples[PSX_SPU_ADPCM_BLOCK_SAMPLES - 1u] == 4096);
        assert(continued_state.history_1 == 4096);
        assert(continued_state.history_2 == 4096);
        assert(psx_spu_adpcm_decode_block(&continued_state, second_block,
                                          second_samples, NULL));
        assert(psx_spu_adpcm_decode_block(&reset_state, second_block,
                                          reset_samples, NULL));
        assert(second_samples[0] == 3840);
        assert(reset_samples[0] == 0);
        assert(second_samples[0] != reset_samples[0]);
    }

    assert(psx_spu_init(&spu));

    /* Four-tap Gaussian interpolation uses the 8-bit fractional phase,
     * preserves signed samples, and saturates its 16-bit output. */
    {
        const int16_t impulse[4] = {0, 0, 0, 32767};
        const int16_t constant[4] = {12000, 12000, 12000, 12000};
        const int16_t loud[4] = {32767, 32767, 32767, 32767};
        assert(psx_spu_gaussian_interpolate(NULL, 0u) == 0);
        assert(psx_spu_gaussian_interpolate(impulse, 0u) == -1);
        assert(psx_spu_gaussian_interpolate(impulse, 0x0800u) == 423);
        assert(psx_spu_gaussian_interpolate(constant, 0u) == 11951);
        assert(psx_spu_gaussian_interpolate(loud, 0u) == 32637);

        /* The 12-bit pitch accumulator exposes exactly 256 Gaussian phases:
         * bits 4..11 select the table phase and bits 0..3 are sub-phase
         * precision that must not alter this four-point lookup. */
        for (unsigned phase = 0u; phase < 256u; ++phase) {
            const uint16_t pitch = (uint16_t)(phase << 4u);
            const int16_t expected =
                psx_spu_gaussian_interpolate(constant, pitch);
            for (unsigned sub_phase = 1u; sub_phase < 16u; ++sub_phase) {
                assert(psx_spu_gaussian_interpolate(
                    constant, (uint16_t)(pitch | sub_phase)) == expected);
            }
        }
    }

    /* One shared LFSR advances once per output frame. The fastest
     * documented shift setting can perform two shifts in one frame. */
    {
        int16_t noise = 0;
        const uint16_t initial_level = spu.noise_level;
        assert(psx_spu_noise_tick(&spu, &noise));
        assert(noise == (int16_t)spu.noise_level);
        assert(spu.noise_level != initial_level);
        assert(spu.noise_timer == (int32_t)0x20000u - 4);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x3c00u));
        spu.noise_timer = 0;
        assert(psx_spu_noise_tick(&spu, &noise));
        assert(spu.noise_timer >= 0);
        assert(psx_spu_noise_tick(NULL, &noise) == false);
        psx_spu_reset(&spu);
        assert(spu.noise_level == 1u);
        assert(spu.noise_timer == 0);
    }
    assert(spu.initialized);

    /* IRQA is programmed in 8-byte units. A matching SPU RAM access
     * raises one consumable event only when SPUCNT bit 6 is enabled. */
    {
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0020u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, 0x1234u));
        assert(!psx_spu_take_irq_event(&spu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, PSX_SPU_IRQ_ENABLE));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, 0x5678u));
        assert(psx_spu_take_irq_event(&spu));
        assert(!psx_spu_take_irq_event(&spu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0021u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, 0x9abcu));
        assert(!psx_spu_take_irq_event(&spu));
        psx_spu_reset(&spu);
    }

    /* Reverb work-RAM reads must also latch IRQA. The reverb base and
     * IRQA are both expressed in 8-byte units. */
    {
        int16_t reverb_sample = 0;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_IRQ_ENABLE));
        spu.reverb_buffer_address = 0x0200u;
        spu.ram[0x0200u] = 0x34u;
        spu.ram[0x0201u] = 0x12u;
        assert(!psx_spu_take_irq_event(&spu));
        assert(psx_spu_reverb_read16(&spu, 0u, &reverb_sample));
        assert(reverb_sample == 0x1234);
        assert(psx_spu_take_irq_event(&spu));
        assert(!psx_spu_take_irq_event(&spu));
        psx_spu_reset(&spu);
    }

    /* SPUSTAT mirrors the applied low six SPUCNT mode bits. It is
     * read-only even when software attempts to write it. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0x8035u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_STATUS_OFFSET, &value));
    assert(value == 0x00b5u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_STATUS_OFFSET, 0xffffu));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_STATUS_OFFSET, &value));
    assert(value == 0x00b5u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0u));

    /* SPUSTAT bit 7 mirrors SPUCNT bit 5; bits 8/9 are direction DREQs. */
    {
        uint16_t fifo_value = 0u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &value));
        assert((value & PSX_SPU_STATUS_DMA_REQUEST) != 0u);
        assert((value & PSX_SPU_STATUS_DMA_WRITE_REQUEST) != 0u);
        assert((value & PSX_SPU_STATUS_DMA_READ_REQUEST) == 0u);
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)i));
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &value));
        assert((value & PSX_SPU_STATUS_DMA_REQUEST) != 0u);
        assert((value & PSX_SPU_STATUS_DMA_WRITE_REQUEST) == 0u);
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &value));
        assert((value & PSX_SPU_STATUS_DMA_REQUEST) != 0u);
        assert((value & PSX_SPU_STATUS_DMA_READ_REQUEST) == 0u);
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x4000u + i)));
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &value));
        assert((value & PSX_SPU_STATUS_DMA_READ_REQUEST) != 0u);
        assert(psx_spu_fifo_pop(&spu, &fifo_value));
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &value));
        assert((value & PSX_SPU_STATUS_DMA_READ_REQUEST) != 0u);
        while (psx_spu_fifo_pop(&spu, &fifo_value)) { }
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &value));
        assert((value & PSX_SPU_STATUS_DMA_READ_REQUEST) == 0u);
        psx_spu_reset(&spu);
    }

    /* FIFO ring ordering, capacity, and direction-specific request levels. */
    {
        uint16_t fifo_value = 0u;
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(!psx_spu_fifo_pop(&spu, &fifo_value));
        assert(psx_spu_fifo_dma_request(&spu, true));
        assert(!psx_spu_fifo_dma_request(&spu, false));
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x1000u + i)));
        assert(!psx_spu_fifo_push(&spu, 0xffffu));
        assert(psx_spu_fifo_count(&spu) == PSX_SPU_FIFO_CAPACITY);
        assert(psx_spu_fifo_dma_request(&spu, false));
        assert(!psx_spu_fifo_dma_request(&spu, true));
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i) {
            assert(psx_spu_fifo_pop(&spu, &fifo_value));
            assert(fifo_value == (uint16_t)(0x1000u + i));
        }
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(!psx_spu_fifo_pop(&spu, &fifo_value));
        for (unsigned i = 0u; i < (PSX_SPU_FIFO_CAPACITY / 4u); ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)i));
        assert(psx_spu_fifo_dma_request(&spu, true));
        assert(psx_spu_fifo_dma_request(&spu, false));
        psx_spu_reset(&spu);
        assert(psx_spu_fifo_count(&spu) == 0u);
    }

    /* FIFO ring wraparound: refill after partial consumption must preserve
     * the unread tail before the newly appended words. */
    {
        uint16_t fifo_value = 0u;
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x2000u + i)));
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY / 2u; ++i) {
            assert(psx_spu_fifo_pop(&spu, &fifo_value));
            assert(fifo_value == (uint16_t)(0x2000u + i));
        }
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY / 2u; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x3000u + i)));
        assert(psx_spu_fifo_count(&spu) == PSX_SPU_FIFO_CAPACITY);
        for (unsigned i = PSX_SPU_FIFO_CAPACITY / 2u;
             i < PSX_SPU_FIFO_CAPACITY; ++i) {
            assert(psx_spu_fifo_pop(&spu, &fifo_value));
            assert(fifo_value == (uint16_t)(0x2000u + i));
        }
        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY / 2u; ++i) {
            assert(psx_spu_fifo_pop(&spu, &fifo_value));
            assert(fifo_value == (uint16_t)(0x3000u + i));
        }
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(!psx_spu_fifo_pop(&spu, &fifo_value));
    }

    /* The explicit FIFO service moves words in both directions while
     * preserving the transfer address and stopping at empty/full limits. */
    {
        size_t moved = 99u;
        uint16_t fifo_value = 0u;
        for (unsigned i = 0u; i < 4u; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x1357u + i)));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0xffffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_spu_fifo_service(&spu, 8u, &moved));
        assert(moved == 4u);
        assert(spu.transfer_address == 0u);
        for (unsigned i = 0u; i < 4u; ++i) {
            const uint32_t address = PSX_SPU_RAM_BYTES - 8u + i * 2u;
            assert(spu.ram[address] == (uint8_t)(0x57u + i));
            assert(spu.ram[address + 1u] == 0x13u);
        }
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(psx_spu_fifo_service(&spu, 8u, &moved));
        assert(moved == 0u);

        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0xffffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_spu_fifo_service(&spu, 4u, &moved));
        assert(moved == 4u);
        assert(spu.transfer_address == 0u);
        assert(psx_spu_fifo_count(&spu) == 4u);
        for (unsigned i = 0u; i < 4u; ++i) {
            assert(psx_spu_fifo_pop(&spu, &fifo_value));
            assert(fifo_value == (uint16_t)(0x1357u + i));
        }

        for (unsigned i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)i));
        assert(psx_spu_fifo_service(&spu, 4u, &moved));
        assert(moved == 0u);
        assert(spu.transfer_address == 0u);
        assert(!psx_spu_fifo_service(&spu, 1u, NULL));
        assert(!psx_spu_fifo_service(NULL, 1u, &moved));
        psx_spu_reset(&spu);
    }



    /* The transfer buffer is 16 32-bit words (32 halfwords): service a full
     * write block or fill a completely empty read buffer. */
    {
        size_t moved = 99u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        for (unsigned i = 0u; i < PSX_SPU_FIFO_BLOCK_WORDS - 1u; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x5100u + i)));
        assert(psx_spu_fifo_service_block(&spu, &moved));
        assert(moved == 0u);
        assert(spu.transfer_address == 0x100u);
        for (unsigned i = PSX_SPU_FIFO_BLOCK_WORDS - 1u;
             i < PSX_SPU_FIFO_CAPACITY; ++i)
            assert(psx_spu_fifo_push(&spu, (uint16_t)(0x5100u + i)));
        assert(psx_spu_fifo_service_block(&spu, &moved));
        assert(moved == PSX_SPU_FIFO_BLOCK_WORDS);
        assert(spu.transfer_address == 0x140u);
        assert(psx_spu_fifo_count(&spu) == 0u);

        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(psx_spu_fifo_service_block(&spu, &moved));
        assert(moved == PSX_SPU_FIFO_BLOCK_WORDS);
        assert(psx_spu_fifo_count(&spu) == PSX_SPU_FIFO_CAPACITY);
        assert(spu.transfer_address == 0x240u);
        assert(!psx_spu_fifo_service_block(NULL, &moved));
        assert(!psx_spu_fifo_service_block(&spu, NULL));
        psx_spu_reset(&spu);
    }

    /* An inactive SPU must overwrite every requested output frame with
     * silence; callers must never receive stale samples from a prior block. */
    {
        int16_t silent_block[6] = {123, -123, 456, -456, 789, -789};
        size_t silent_frames = 99u;
        assert(psx_spu_mix_block(&spu, silent_block, 3u, &silent_frames));
        assert(silent_frames == 3u);
        for (unsigned i = 0u; i < 6u; ++i)
            assert(silent_block[i] == 0);
        silent_frames = 99u;
        assert(!psx_spu_mix_block(&spu, NULL, 3u, &silent_frames));
        assert(silent_frames == 0u);
        assert(!psx_spu_mix_block(&spu, silent_block, 3u, NULL));
    }

    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR, 0x1234u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR, &value));
    assert(value == 0x1234u);

    /* Voice register space is ordinary 16-bit register storage. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x0e0u, 0x7fffu));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + 0x0e0u, &value));
    assert(value == 0x7fffu);

    /* A keyed-on voice fetches, decodes and consumes a RAM ADPCM block. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0020u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    adpcm_block[0] = 0u;
    adpcm_block[1] = 0x01u; /* End-of-sound marker on this block. */
    adpcm_block[2] = 0x71u;
    adpcm_block[3] = 0x0fu;
    for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
        const uint16_t word = (uint16_t)(adpcm_block[i] |
                                ((uint16_t)adpcm_block[i + 1u] << 8u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, word));
    }
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
    assert(psx_spu_voice_next_sample(&spu, 0u, &voice_sample));
    assert(voice_sample == 4096);
    for (unsigned i = 1u; i < PSX_SPU_ADPCM_BLOCK_SAMPLES; ++i)
        assert(psx_spu_voice_next_sample(&spu, 0u, &voice_sample));
    assert(psx_spu_active_voice_mask(&spu) == 0u);
    assert(!psx_spu_voice_next_sample(&spu, 0u, &voice_sample));

    /* ADPCM loop-start (0x02) captures the repeat address; an end+repeat
     * block (0x05) jumps back instead of deactivating the voice. */
    {
        uint8_t loop_start[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        uint8_t loop_end[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        uint16_t repeat_register = 0u;
        loop_start[1] = 0x02u;
        loop_start[2] = 0x11u;
        loop_end[1] = 0x05u;
        loop_end[2] = 0x22u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0060u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0060u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            uint16_t word = (uint16_t)(loop_start[i] |
                              ((uint16_t)loop_start[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            uint16_t word = (uint16_t)(loop_end[i] |
                              ((uint16_t)loop_end[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
        for (unsigned i = 0u; i < 2u * PSX_SPU_ADPCM_BLOCK_SAMPLES; ++i)
            assert(psx_spu_voice_next_sample(&spu, 0u, &voice_sample));
        assert(psx_spu_active_voice_mask(&spu) == 0x00000001u);
        assert(spu.voices[0].repeat_address == 0x0060u);
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + 0x00eu,
                              &repeat_register));
        assert(repeat_register == 0x0060u);
        assert(spu.voices[0].playback_address == 0x0300u);
        assert(psx_spu_voice_next_sample(&spu, 0u, &voice_sample));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    }

    /* A software-programmed repeat address is honored even when the
     * stream contains no loop-start marker. */
    {
        uint8_t programmed_loop[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        programmed_loop[1] = 0x05u; /* End + repeat, no loop-start. */
        programmed_loop[2] = 0x33u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0070u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x00eu, 0x0080u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0070u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            const uint16_t word = (uint16_t)(programmed_loop[i] |
                                    ((uint16_t)programmed_loop[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_SAMPLES; ++i)
            assert(psx_spu_voice_next_sample(&spu, 0u, &voice_sample));
        assert(psx_spu_active_voice_mask(&spu) == 0x00000001u);
        assert(spu.voices[0].repeat_address == 0x0080u);
        assert(spu.voices[0].playback_address == 0x0400u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    }

    /* Two voices keep independent software-programmed repeat addresses
     * while reaching their end+repeat blocks in interleaved calls. */
    {
        uint8_t voice0_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        uint8_t voice1_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        voice0_block[1] = 0x05u;
        voice0_block[2] = 0x44u;
        voice1_block[1] = 0x05u;
        voice1_block[2] = 0x55u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x00a0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x016u, 0x00a2u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x00eu, 0x0090u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x01eu, 0x00b0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x00a0u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            uint16_t word = (uint16_t)(voice0_block[i] |
                              ((uint16_t)voice0_block[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            uint16_t word = (uint16_t)(voice1_block[i] |
                              ((uint16_t)voice1_block[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0003u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_SAMPLES; ++i) {
            assert(psx_spu_voice_next_sample(&spu, 0u, &voice_sample));
            assert(psx_spu_voice_next_sample(&spu, 1u, &voice_sample));
        }
        assert(spu.voices[0].repeat_address == 0x0090u);
        assert(spu.voices[1].repeat_address == 0x00b0u);
        assert(spu.voices[0].playback_address == 0x0480u);
        assert(spu.voices[1].playback_address == 0x0580u);
        assert(psx_spu_active_voice_mask(&spu) == 0x00000003u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0003u));
    }

    /* All 24 hardware voices retain independent ADPCM cursors and
     * decoded caches when their first samples are requested interleaved. */
    {
        const uint16_t base_address_units = 0x0100u;
        uint8_t voice_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET,
                               base_address_units));
        for (unsigned voice = 0u; voice < PSX_SPU_VOICE_COUNT; ++voice) {
            const uint32_t register_offset =
                voice * PSX_SPU_VOICE_REGISTER_BYTES;
            const uint8_t nibble = (uint8_t)((voice % 7u) + 1u);
            memset(voice_block, 0, sizeof(voice_block));
            voice_block[2] = nibble;
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   register_offset + 0x06u,
                                   (uint16_t)(base_address_units +
                                              voice * 2u)));
            for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
                const uint16_t word = (uint16_t)(voice_block[i] |
                    ((uint16_t)voice_block[i + 1u] << 8u));
                assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                       PSX_SPU_TRANSFER_DATA_OFFSET, word));
            }
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0xffffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_HIGH_OFFSET, 0x00ffu));
        assert(psx_spu_active_voice_mask(&spu) == 0x00ffffffu);
        for (unsigned voice = 0u; voice < PSX_SPU_VOICE_COUNT; ++voice) {
            const uint8_t nibble = (uint8_t)((voice % 7u) + 1u);
            assert(psx_spu_voice_next_sample(&spu, voice, &voice_sample));
            assert(voice_sample == (int16_t)(nibble * 4096u));
            assert(spu.voices[voice].sample_index == 1u);
            assert(spu.voices[voice].playback_address ==
                   ((uint32_t)base_address_units * 8u) +
                   ((voice + 1u) * PSX_SPU_ADPCM_BLOCK_BYTES));
        }
        assert(psx_spu_active_voice_mask(&spu) == 0x00ffffffu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0xffffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_HIGH_OFFSET, 0x00ffu));
        assert(psx_spu_active_voice_mask(&spu) == 0u);
    }

    /* Pitch phase holds/repeats source samples below 1x and advances
     * multiple decoded samples above 1x. */
    {
        uint8_t pitch_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        pitch_block[2] = 0x21u; /* decoded samples: 4096, 8192 */
        pitch_block[3] = 0x43u; /* then 12288, 16384 */
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0x0800u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0030u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0030u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            const uint16_t word = (uint16_t)(pitch_block[i] |
                                    ((uint16_t)pitch_block[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
        assert(psx_spu_voice_render_sample(&spu, 0u, &rendered_sample));
        assert(rendered_sample == -1);
        assert(psx_spu_voice_render_sample(&spu, 0u, &rendered_sample));
        assert(rendered_sample == 53);
        assert(psx_spu_voice_render_sample(&spu, 0u, &rendered_sample));
        assert(rendered_sample == 607);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0x2000u));
        assert(psx_spu_voice_render_sample(&spu, 0u, &rendered_sample));
        assert(rendered_sample == 2099);
        assert(spu.voices[0].pitch_phase == 0x0800u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    }

    /* Pitch modulation is applied by the real voice renderer, not
     * merely by the effective-pitch helper: +0x4000 on voice 0 raises
     * voice 1's 0x1000 step to 0x1800 for this output frame. */
    {
        uint8_t modulated_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        psx_spu_reset(&spu);
        spu.voices[0].output_sample = 0x4000;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x014u, 0x1000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x016u, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_PITCH_MOD_LOW_OFFSET, 0x0002u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            const uint16_t word = (uint16_t)(modulated_block[i] |
                                    ((uint16_t)modulated_block[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0002u));
        assert(psx_spu_voice_effective_pitch(&spu, 1u) == 0x1800u);
        assert(psx_spu_voice_render_sample(&spu, 1u, &rendered_sample));
        assert(spu.voices[1].pitch_phase == 0x0800u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0002u));
    }

    /* ADSR: fast linear attack reaches full scale; Key-Off enters
     * linear release and eventually clears the active voice. */
    {
        uint16_t envelope = 0u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x018u,
                               0x000fu)); /* voice 1 ADSR1, max sustain */
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x01au,
                               0x0000u)); /* voice 1 linear, fastest release */
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0002u));
        assert(spu.voices[1].envelope_phase == PSX_SPU_ADSR_ATTACK);
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 14336u);
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 14336u); /* divider has not overflowed yet */
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 28672u);
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 28672u);
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == PSX_SPU_ENVELOPE_MAX);
        assert(spu.voices[1].envelope_phase == PSX_SPU_ADSR_SUSTAIN);
        assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + 0x01cu, &value));
        assert(value == PSX_SPU_ENVELOPE_MAX);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0002u));
        assert(spu.voices[1].envelope_phase == PSX_SPU_ADSR_RELEASE);
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 16383u);
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 16383u);
        assert(!psx_spu_voice_envelope_tick(&spu, 1u, &envelope));
        assert(envelope == 0u);
        assert((psx_spu_active_voice_mask(&spu) & 0x0002u) == 0u);
    }


    /* ADSR state is per voice: a fast attack must not advance a slower
     * neighboring voice's envelope or phase. */
    {
        uint16_t envelope0 = 0u;
        uint16_t envelope1 = 0u;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x008u, 0x000fu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x018u, 0x7f00u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0003u));
        for (unsigned i = 0u; i < 5u; ++i)
            assert(psx_spu_voice_envelope_tick(&spu, 0u, &envelope0));
        assert(psx_spu_voice_envelope_tick(&spu, 1u, &envelope1));
        assert(envelope0 == PSX_SPU_ENVELOPE_MAX);
        assert(envelope1 == 0u);
        assert(spu.voices[0].envelope_phase == PSX_SPU_ADSR_DECAY ||
               spu.voices[0].envelope_phase == PSX_SPU_ADSR_SUSTAIN);
        assert(spu.voices[1].envelope_phase == PSX_SPU_ADSR_ATTACK);
        assert(spu.voices[1].envelope_counter !=
               spu.voices[0].envelope_counter);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0003u));
    }

    /* First stereo mixer path: ADPCM sample * ADSR envelope * fixed L/R
     * voice volumes. The right channel is muted independently. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
    {
        uint8_t mix_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        mix_block[2] = 0x01u; /* first decoded sample = 4096 */
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x0000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0x1000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x008u, 0x000fu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x00au, 0x0000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            const uint16_t word = (uint16_t)(mix_block[i] |
                                    ((uint16_t)mix_block[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
        assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        /* The Gaussian filter has startup history; after one source-step
         * the decoded positive samples emerge from its four-tap window. */
        assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(mixed_left > 0);
        assert(mixed_right == 0);
        assert(spu.voices[0].envelope_level > 0u);
        assert(!psx_spu_mix_sample(NULL, &mixed_left, &mixed_right));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    }


    /* Main volume is applied after voice mixing, independently per channel. */
    {
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x1fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        spu.active_voices = 1u;
        spu.voices[0].volume_left = 0x3fffu;
        spu.voices[0].volume_right = 0x3fffu;
        spu.voices[0].volume_sweep_left.level = 0x7ffe;
        spu.voices[0].volume_sweep_right.level = 0x7ffe;
        spu.voices[0].pitch = 0x1000u;
        spu.voices[0].envelope_level = PSX_SPU_ENVELOPE_MAX;
        spu.voices[0].envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        spu.voices[0].block_valid = true;
        for (unsigned i = 0u; i < 5u; ++i)
            spu.voices[0].decoded_samples[i] = 10000;
        spu.voices[0].sample_index = 0u;
        /* Fill the four-tap history before checking steady-state gain. */
        for (unsigned i = 0u; i < 4u; ++i)
            assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(mixed_right > 9000 && mixed_right < 11000);
        assert(mixed_left > 4000 && mixed_left < 6000);
        assert(mixed_left < mixed_right);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x4000u));
        assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(mixed_left < 0 && mixed_right > 0);
    }

    /* Sweep volume uses the 44.1 kHz rate unit and runs independently
     * of voice Key-On. Direct mode initializes the current level; 0x8000
     * then performs a fast linear positive ramp. */
    {
        PsxSpuVolumeSweep sweep = {0, 0};
        assert(psx_spu_volume_sweep_tick(0x0000u, &sweep));
        assert(sweep.level == 0);
        assert(psx_spu_volume_sweep_tick(0x8000u, &sweep));
        assert(sweep.level == 14336);
        assert(psx_spu_volume_sweep_tick(0x8000u, &sweep));
        assert(sweep.level == 14336); /* divider has not overflowed */
        assert(psx_spu_volume_sweep_tick(0x8000u, &sweep));
        assert(sweep.level == 28672);
        assert(psx_spu_volume_sweep_tick(0x8000u, &sweep));
        assert(sweep.level == 28672); /* divider's low half */
        assert(psx_spu_volume_sweep_tick(0x8000u, &sweep));
        assert(sweep.level == INT16_MAX);
        assert(!psx_spu_volume_sweep_tick(0x8000u, NULL));

        assert(psx_spu_volume_sweep_tick(0x4000u, &sweep));
        assert(sweep.level == INT16_MIN);
        assert(psx_spu_volume_sweep_tick(0xb000u, &sweep));
        assert(sweep.level == -18432);
        assert(psx_spu_volume_sweep_tick(0xb000u, &sweep));
        assert(sweep.level == -18432); /* divider's low half */
        assert(psx_spu_volume_sweep_tick(0xb000u, &sweep));
        assert(sweep.level == -4096);
        assert(psx_spu_volume_sweep_tick(0xb000u, &sweep));
        assert(sweep.level == -4096); /* divider's low half */
        assert(psx_spu_volume_sweep_tick(0xb000u, &sweep));
        assert(sweep.level == 0);
    }

    /* Per-voice sweep state advances even when the voice is not keyed on. */
    {
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x0000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x8000u));
        for (unsigned i = 0u; i < 5u; ++i)
            assert(!psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(spu.voices[0].volume_sweep_left.level == INT16_MAX);
    }

    /* Two full-scale voices must saturate the stereo accumulator rather
     * than wrap when their positive samples are summed. */
    {
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        spu.active_voices = 0x00000003u;
        for (unsigned i = 0u; i < 2u; ++i) {
            PsxSpuVoice *voice = &spu.voices[i];
            voice->volume_left = 0x3fffu;
            voice->volume_right = 0x3fffu;
            voice->volume_sweep_left.level = 0x7ffe;
            voice->volume_sweep_right.level = 0x7ffe;
            voice->pitch = 0x1000u;
            voice->envelope_level = PSX_SPU_ENVELOPE_MAX;
            voice->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
            voice->block_valid = true;
            for (unsigned sample = 0u; sample < 4u; ++sample)
                voice->decoded_samples[sample] = 28672;
            voice->sample_index = 0u;
        }
        /* Allow the four-tap interpolation history to fill before checking
         * full-scale summation across simultaneous voices. */
        for (unsigned frame = 0u; frame < 4u; ++frame)
            assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(mixed_left == 32767);
        assert(mixed_right == 32767);
        assert(spu.voices[0].sample_index == 5u);
        assert(spu.voices[1].sample_index == 5u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0003u));
    }

    /* All 24 voices contribute to both channels at once. Positive and
     * negative peaks must saturate symmetrically without losing voices. */
    {
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        spu.active_voices = 0x00ffffffu;
        for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i) {
            PsxSpuVoice *voice = &spu.voices[i];
            voice->volume_left = 0x3fffu;
            voice->volume_right = 0x3fffu;
            voice->pitch = 0x1000u;
            voice->envelope_level = PSX_SPU_ENVELOPE_MAX;
            voice->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
            voice->block_valid = true;
            for (unsigned sample = 0u; sample < 5u; ++sample)
                voice->decoded_samples[sample] = 2000;
            for (unsigned sample = 5u; sample < 10u; ++sample)
                voice->decoded_samples[sample] = -2000;
            voice->sample_index = 0u;
        }
        /* Positive samples fill the interpolation window; five further
         * frames flush them before the negative peak is checked. */
        for (unsigned frame = 0u; frame < 4u; ++frame)
            assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(mixed_left == 32767);
        assert(mixed_right == 32767);
        assert(psx_spu_active_voice_mask(&spu) == 0x00ffffffu);
        for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i)
            assert(spu.voices[i].sample_index == 5u);

        for (unsigned frame = 0u; frame < 5u; ++frame)
            assert(psx_spu_mix_sample(&spu, &mixed_left, &mixed_right));
        assert(mixed_left == -32768);
        assert(mixed_right == -32768);
        assert(psx_spu_active_voice_mask(&spu) == 0x00ffffffu);
        for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i)
            assert(spu.voices[i].sample_index == 10u);
        psx_spu_reset(&spu);
    }

    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));

    /* Fixed-size interleaved stereo PCM blocks: active voice samples are
     * mixed, and the remainder is explicitly zero-filled after voice end. */
    {
        uint8_t pcm_adpcm[PSX_SPU_ADPCM_BLOCK_BYTES] = {0};
        pcm_adpcm[1] = 0x01u; /* End-of-sound marker */
        pcm_adpcm[2] = 0x11u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0x1000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0050u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x008u, 0x000fu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0050u));
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; i += 2u) {
            const uint16_t word = (uint16_t)(pcm_adpcm[i] |
                                    ((uint16_t)pcm_adpcm[i + 1u] << 8u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_TRANSFER_DATA_OFFSET, word));
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
        assert(psx_spu_mix_block(&spu, pcm_block, 64u, &pcm_frames));
        assert(pcm_frames == 64u);
        /* Frame zero contains the Gaussian filter's startup transient;
         * the following frame carries the first positive decoded output. */
        assert(pcm_block[2] > 0);
        assert(pcm_block[3] > 0);
        for (unsigned i = 56u; i < 128u; ++i)
            assert(pcm_block[i] == 0);
        assert(!psx_spu_mix_block(NULL, pcm_block, 64u, &pcm_frames));
        assert(pcm_frames == 0u);
        assert(psx_spu_mix_block(&spu, NULL, 0u, &pcm_frames));
        assert(pcm_frames == 0u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    }

    /* The named reverb register map matches the PS1 register layout:
     * depth, work-area base, routing and all 32 DSP parameters. */
    assert(PSX_SPU_REVERB_OUTPUT_VOLUME_LEFT_OFFSET == 0x084u);
    assert(PSX_SPU_REVERB_OUTPUT_VOLUME_RIGHT_OFFSET == 0x086u);
    assert(PSX_SPU_REVERB_ENABLE_LOW_OFFSET == 0x198u);
    assert(PSX_SPU_REVERB_ENABLE_HIGH_OFFSET == 0x19au);
    assert(PSX_SPU_REVERB_WORK_AREA_START_OFFSET == 0x1a2u);
    assert(PSX_SPU_REVERB_CONFIG_DAPF1_OFFSET == 0x1c0u);
    assert(PSX_SPU_REVERB_CONFIG_VRIN_OFFSET == 0x1feu);

    /* Reverb parameter MMIO window: all 32 halfword registers are
     * independently readable/writable before the DSP path is implemented. */
    {
        uint16_t reverb_value;
        for (unsigned offset = PSX_SPU_REVERB_REGISTER_START_OFFSET;
             offset <= PSX_SPU_REVERB_REGISTER_END_OFFSET; offset += 2u) {
            const uint16_t pattern = (uint16_t)(0x5100u | (offset >> 1u));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + offset,
                                   pattern));
            assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + offset,
                                  &reverb_value));
            assert(reverb_value == pattern);
        }
        assert(!psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_REVERB_REGISTER_END_OFFSET + 2u,
                               &reverb_value));
    }


    /* Reverb work-area cursor starts at ESA, resolves relative offsets in
     * eight-byte units, clamps below ESA, and wraps at the 512 KiB boundary. */
    {
        const uint32_t base = 0x7ff00u;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_REVERB_WORK_AREA_START_OFFSET,
                               (uint16_t)(base / 8u)));
        assert(spu.reverb_buffer_address == base);
        assert(psx_spu_reverb_resolve_address(&spu, 0u) == base);
        assert(psx_spu_reverb_resolve_address(&spu, 2u) == base + 16u);
        assert(psx_spu_reverb_resolve_address(&spu, 0x0200u) == base);
        spu.reverb_buffer_address = PSX_SPU_REVERB_BUFFER_END_ADDRESS;
        psx_spu_reverb_advance(&spu);
        assert(spu.reverb_buffer_address == base);
        assert(psx_spu_reverb_resolve_address(&spu, 0u) == base);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0u));
        assert(spu.reverb_buffer_address == 0u);
        assert(psx_spu_reverb_resolve_address(&spu, 0xffffu) == 0x7fff8u);
        assert(!psx_spu_reverb_resolve_address(NULL, 0u));
    }


    /* Reverb arithmetic uses signed Q15 products (divide by 0x8000)
     * and clamps work-RAM samples to the signed 16-bit range. */
    assert(psx_spu_reverb_multiply_q15(16384, 16384) == 8192);
    assert(psx_spu_reverb_multiply_q15(-16384, 16384) == -8192);
    assert(psx_spu_reverb_multiply_q15(32767, 32767) == 32766);
    assert(psx_spu_reverb_multiply_q15(-32768, 32767) == -32767);
    assert(psx_spu_reverb_multiply_q15(-32768, -32768) == 32768);
    assert(psx_spu_reverb_multiply_q15(0, -32768) == 0);
    assert(psx_spu_reverb_saturate(40000) == 32767);
    assert(psx_spu_reverb_saturate(-40000) == -32768);
    assert(psx_spu_reverb_saturate(1234) == 1234);
    assert(psx_spu_reverb_saturate(-1234) == -1234);


    /* First IIR reflection stage: input gain, feedback history, wall
     * coefficient and opposite-channel DIFF delay taps. */
    {
        const uint32_t cursor = 0x100u;
        const uint32_t reg_base = PSX_SPU_BASE_ADDR;
        int16_t sample;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0u));
        spu.reverb_buffer_address = cursor;
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_VLIN_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_VRIN_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_VWALL_OFFSET, 0u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_VIIR_OFFSET, 0x4000u));

        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_MLSAME_OFFSET, 2u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_MRSAME_OFFSET, 6u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_MLDIFF_OFFSET, 10u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_MRDIFF_OFFSET, 14u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_DLSAME_OFFSET, 4u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_DRSAME_OFFSET, 8u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_DRDIFF_OFFSET, 12u));
        assert(psx_spu_write16(&spu, reg_base +
            PSX_SPU_REVERB_CONFIG_DLDIFF_OFFSET, 16u));

        spu.ram[0x10eu] = 0xc8u; spu.ram[0x10fu] = 0x00u;
        spu.ram[0x12eu] = 0x90u; spu.ram[0x12fu] = 0x01u;
        spu.ram[0x14eu] = 0x58u; spu.ram[0x14fu] = 0x02u;
        spu.ram[0x16eu] = 0x20u; spu.ram[0x16fu] = 0x03u;

        assert(psx_spu_reverb_process_reflections(&spu, 1000, 2000));
        assert(psx_spu_reverb_read16(&spu, 2u, &sample));
        assert(sample == 350);
        assert(psx_spu_reverb_read16(&spu, 6u, &sample));
        assert(sample == 700);
        assert(psx_spu_reverb_read16(&spu, 10u, &sample));
        assert(sample == 550);
        assert(psx_spu_reverb_read16(&spu, 14u, &sample));
        assert(sample == 900);
        assert(!psx_spu_reverb_process_reflections(NULL, 0, 0));
        psx_spu_reset(&spu);
    }

    /* Exercise IRQ detection through the real reverb reflection path,
     * not only through the public RAM-read helper. */
    {
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_IRQ_ENABLE));
        spu.reverb_buffer_address = 0x0200u;
        assert(!psx_spu_take_irq_event(&spu));
        assert(psx_spu_reverb_process_reflections(&spu, 0, 0));
        assert(psx_spu_take_irq_event(&spu));
        assert(!psx_spu_take_irq_event(&spu));
        psx_spu_reset(&spu);
    }

    /* Complete reverb network: four parallel comb taps feed two serial
     * all-pass stages, then independent EVOL outputs. */
    {
        const uint32_t base = 0x100u;
        int16_t wet_left = 0;
        int16_t wet_right = 0;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0u));
        spu.reverb_buffer_address = base;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0022u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_REVERB_MASTER_ENABLE | PSX_SPU_IRQ_ENABLE));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VCOMB1_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VCOMB2_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VCOMB3_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VCOMB4_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLCOMB1_OFFSET, 2u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLCOMB2_OFFSET, 4u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLCOMB3_OFFSET, 6u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLCOMB4_OFFSET, 8u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRCOMB1_OFFSET, 2u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRCOMB2_OFFSET, 4u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRCOMB3_OFFSET, 6u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRCOMB4_OFFSET, 8u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLAPF1_OFFSET, 10u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRAPF1_OFFSET, 14u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLAPF2_OFFSET, 12u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRAPF2_OFFSET, 16u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_OUTPUT_VOLUME_LEFT_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_OUTPUT_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_reverb_write16(&spu, 2u, 1000));
        assert(psx_spu_reverb_write16(&spu, 4u, 2000));
        assert(psx_spu_reverb_write16(&spu, 6u, 3000));
        assert(psx_spu_reverb_write16(&spu, 8u, 4000));
        assert(psx_spu_reverb_write16(&spu, 10u, 111));
        assert(psx_spu_reverb_write16(&spu, 12u, 222));
        assert(psx_spu_reverb_write16(&spu, 14u, 111));
        assert(psx_spu_reverb_write16(&spu, 16u, 222));
        /* The seed write to relative address 2 already crossed IRQA.
         * Drain it, then prove the complete comb/all-pass network raises it. */
        assert(psx_spu_take_irq_event(&spu));
        assert(!psx_spu_take_irq_event(&spu));
        assert(psx_spu_reverb_process(&spu, 0, 0,
                                      &wet_left, &wet_right));
        assert(psx_spu_take_irq_event(&spu));
        assert(!psx_spu_take_irq_event(&spu));
        assert(wet_left == 221);
        assert(wet_right == 110);
        wet_left = (int16_t)((uint16_t)spu.ram[base + 10u * 8u] |
            ((uint16_t)spu.ram[base + 10u * 8u + 1u] << 8u));
        assert(wet_left == 5000);
        wet_left = (int16_t)((uint16_t)spu.ram[base + 12u * 8u] |
            ((uint16_t)spu.ram[base + 12u * 8u + 1u] << 8u));
        assert(wet_left == 111);
        assert(spu.reverb_buffer_address == base + 2u);
        assert(!psx_spu_reverb_process(&spu, 0, 0, NULL, &wet_right));
    }

    /* The 39-tap FIR adds a 19-frame group delay to the 2x wet
     * interpolator, then settles to unity gain on both channels. */
    {
        const uint32_t base = 0x100u;
        int16_t output_left = 0;
        int16_t output_right = 0;
        int16_t delayed_left = 0;
        int16_t delayed_right = 0;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0u));
        spu.reverb_buffer_address = base;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_OUTPUT_VOLUME_LEFT_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_OUTPUT_VOLUME_RIGHT_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLAPF1_OFFSET, 10u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRAPF1_OFFSET, 14u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLAPF2_OFFSET, 12u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRAPF2_OFFSET, 16u));
        for (unsigned tick = 0u; tick < 40u; ++tick) {
            const uint32_t cursor = base + tick * 2u;
            const uint32_t addresses[4] = {
                cursor + 10u * 8u, cursor + 12u * 8u,
                cursor + 14u * 8u, cursor + 16u * 8u
            };
            const uint16_t values[4] = {2000u, 2000u, 3000u, 3000u};
            for (unsigned i = 0u; i < 4u; ++i) {
                spu.ram[addresses[i]] = (uint8_t)values[i];
                spu.ram[addresses[i] + 1u] = (uint8_t)(values[i] >> 8u);
            }
        }

        for (unsigned frame = 0u; frame < 80u; ++frame) {
            (void)psx_spu_mix_sample(&spu, &output_left, &output_right);
            if (frame == 19u) {
                delayed_left = output_left;
                delayed_right = output_right;
            }
        }
        assert(delayed_left > 1900 && delayed_left < 2100);
        assert(delayed_right > 0);
        assert(output_left > 1900 && output_left < 2100);
        assert(output_right > 2900 && output_right < 3100);
        assert(spu.reverb_buffer_address == base + 80u);
    }

    /* EON routes selected voice samples through the input FIR and into the
     * reflection network. Clearing EON preserves dry audio but leaves the
     * reverb input history and work area untouched. */
    {
        const uint32_t base = 0x100u;
        int16_t output_left = 0;
        int16_t output_right = 0;
        bool reflection_written = false;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_REVERB_MASTER_ENABLE));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_ENABLE_LOW_OFFSET, 1u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VLIN_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VRIN_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_VIIR_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLSAME_OFFSET, 10u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRSAME_OFFSET, 12u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MLDIFF_OFFSET, 14u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_CONFIG_MRDIFF_OFFSET, 16u));
        spu.reverb_buffer_address = base;
        spu.active_voices = 1u;
        spu.voices[0].envelope_level = PSX_SPU_ENVELOPE_MAX;
        spu.voices[0].envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        spu.voices[0].current_sample_valid = true;
        spu.voices[0].current_sample = 10000;
        for (unsigned tap = 0u; tap < 4u; ++tap)
            spu.voices[0].sample_history[tap] = 10000;
        for (unsigned frame = 0u; frame < 80u; ++frame) {
            assert(psx_spu_mix_sample(&spu, &output_left, &output_right));
            assert(output_left > 9000 && output_right > 9000);
        }
        for (unsigned i = 0u; i < PSX_SPU_REVERB_FIR_TAPS; ++i)
            assert(spu.reverb_input_history_left[i] > 9000);
        for (uint32_t i = base; i < base + 0x300u; ++i)
            if (spu.ram[i] != 0u) reflection_written = true;
        assert(reflection_written);

        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_REVERB_MASTER_ENABLE));
        spu.active_voices = 1u;
        spu.voices[0].envelope_level = PSX_SPU_ENVELOPE_MAX;
        spu.voices[0].envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        spu.voices[0].current_sample_valid = true;
        spu.voices[0].current_sample = 10000;
        for (unsigned tap = 0u; tap < 4u; ++tap)
            spu.voices[0].sample_history[tap] = 10000;
        for (unsigned frame = 0u; frame < 80u; ++frame) {
            assert(psx_spu_mix_sample(&spu, &output_left, &output_right));
            assert(output_left > 9000 && output_right > 9000);
        }
        for (unsigned i = 0u; i < PSX_SPU_REVERB_FIR_TAPS; ++i)
            assert(spu.reverb_input_history_left[i] == 0);
        for (uint32_t i = base; i < base + 0x300u; ++i)
            assert(spu.ram[i] == 0u);
    }

    /* Reverb sample accesses are signed little-endian halfwords and remain
     * inside the ESA..7FFFEh work area, including at the final RAM word. */
    {
        int16_t sample = 0;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_REVERB_WORK_AREA_START_OFFSET,
                               0xfffeu));
        assert(psx_spu_reverb_write16(&spu, 0u, (int16_t)-12345));
        assert(spu.ram[0x7fff0u] == 0xc7u);
        assert(spu.ram[0x7fff1u] == 0xcfu);
        assert(psx_spu_reverb_read16(&spu, 0u, &sample));
        assert(sample == -12345);
        assert(psx_spu_reverb_write16(&spu, 0xffffu, (int16_t)23456));
        assert(psx_spu_reverb_read16(&spu, 0xffffu, &sample));
        assert(sample == 23456);
        assert(!psx_spu_reverb_read16(&spu, 0u, NULL));
        assert(!psx_spu_reverb_write16(NULL, 0u, 1));
        psx_spu_reset(&spu);
    }

    /* PMON uses the previous voice's signed post-envelope output as a
     * 0.00..1.99 pitch multiplier; voice 0 cannot be modulated. */
    {
        psx_spu_reset(&spu);
        spu.voices[0].output_sample = 0x4000;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x014u, 0x2000u));
        assert(psx_spu_voice_effective_pitch(&spu, 1u) == 0x2000u);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_PITCH_MOD_LOW_OFFSET, 0x0002u));
        assert(psx_spu_voice_effective_pitch(&spu, 1u) == 0x3000u);
        assert(psx_spu_voice_effective_pitch(&spu, 0u) == 0u);
        spu.voices[15].output_sample = -0x4000;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x104u, 0x2000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_PITCH_MOD_HIGH_OFFSET, 0x0001u));
        assert(psx_spu_voice_effective_pitch(&spu, 16u) == 0x1000u);
        spu.voices[0].output_sample = INT16_MAX;
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x014u, 0x7fffu));
        assert(psx_spu_voice_effective_pitch(&spu, 1u) == 0x4000u);
        assert(psx_spu_voice_effective_pitch(&spu, PSX_SPU_VOICE_COUNT) == 0u);
        psx_spu_reset(&spu);
    }

    /* NON replaces ADPCM with the single shared noise generator at the
     * voice mixer input; it still passes through envelope and stereo gain. */
    {
        int16_t noise_left = 0;
        int16_t noise_right = 0;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_NOISE_ENABLE_LOW_OFFSET, 1u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 1u));
        spu.voices[0].envelope_level = PSX_SPU_ENVELOPE_MAX;
        spu.voices[0].envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        spu.noise_level = 0x4000u;
        spu.noise_timer = 0;
        assert(psx_spu_mix_sample(&spu, &noise_left, &noise_right));
        assert(noise_left != 0);
        assert(noise_right == noise_left);
        psx_spu_reset(&spu);
    }

    /* Typed voice registers expose 24 independent parameter banks. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x1111u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x2222u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x004u, 0xffffu));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x006u, 0x0123u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x008u, 0x4567u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x00au, 0x89abu));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x00eu, 0x0321u));
    assert(spu.voices[0].volume_left == 0x1111u);
    assert(spu.voices[0].volume_right == 0x2222u);
    assert(spu.voices[0].pitch == 0xffffu); /* raw PITCH retained for PMON */
    assert(spu.voices[0].start_address == 0x0123u);
    assert(spu.voices[0].adsr1 == 0x4567u);
    assert(spu.voices[0].adsr2 == 0x89abu);
    assert(spu.voices[0].repeat_address == 0x0321u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x00cu, 0x7777u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + 0x00cu, &value));
    assert(value == spu.voices[0].envelope_level);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x170u, 0x5a5au));
    assert(spu.voices[23].volume_left == 0x5a5au);

    /* Key-on/off registers update the 24-voice active mask and read as zero. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_ON_LOW_OFFSET, 0x8001u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_ON_HIGH_OFFSET, 0x0081u));
    assert(psx_spu_active_voice_mask(&spu) == 0x00818001u);
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_KEY_ON_LOW_OFFSET, &value));
    assert(value == 0u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_OFF_HIGH_OFFSET, 0x0080u));
    assert(psx_spu_active_voice_mask(&spu) == 0x00018000u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0x1234u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_CONTROL_OFFSET, &value));
    assert(value == 0x1234u);

    /* Transfer address is expressed in 8-byte units; data port advances
     * by one 16-bit word for each access in direct-access mode. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0010u));
    assert(spu.transfer_address == 0x80u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0xabcd));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x1357u));
    assert(spu.transfer_address == 0x84u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0010u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &value));
    assert(value == 0xabcdu);
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &value));
    assert(value == 0x1357u);

    /* In DMA transfer modes, the MMIO data port is the FIFO endpoint;
     * servicing the FIFO, not CPU register access, advances SPU RAM. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0010u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0x0020u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x2468u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x1357u));
    assert(psx_spu_fifo_count(&spu) == 2u);
    assert(spu.transfer_address == 0x80u);
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &value));
    assert(value == 0u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0x0030u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &value));
    assert(value == 0x2468u);
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &value));
    assert(value == 0x1357u);
    assert(psx_spu_fifo_count(&spu) == 0u);
    assert(spu.transfer_address == 0x80u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0u));

    /* Byte accesses preserve the other byte in a register. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x20u, 0x1122u));
    assert(psx_spu_write8(&spu, PSX_SPU_BASE_ADDR + 0x21u, 0xaau));
    assert(psx_spu_read8(&spu, PSX_SPU_BASE_ADDR + 0x20u, &byte));
    assert(byte == 0x22u);
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + 0x20u, &value));
    assert(value == 0xaa22u);

    /* The FIFO-like transfer port is intentionally word-only. */
    assert(!psx_spu_read8(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &byte));
    assert(!psx_spu_write8(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x12u));

    /* RAM wraps at 512 KiB. */
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0xffffu));
    assert(spu.transfer_address == PSX_SPU_RAM_BYTES - 8u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x55aau));
    assert(spu.transfer_address == PSX_SPU_RAM_BYTES - 6u);

    /* Block PCM output must preserve hard left/right panning across voices. */
    {
        int16_t stereo_block[16] = {0};
        size_t stereo_frames = 0u;
        for (unsigned pan = 0u; pan < 2u; ++pan) {
            psx_spu_reset(&spu);
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
            assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                                   PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
            spu.active_voices = 1u << pan;
            {
                PsxSpuVoice *voice = &spu.voices[pan];
                voice->pitch = 0x1000u;
                voice->envelope_level = PSX_SPU_ENVELOPE_MAX;
                voice->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
                voice->block_valid = true;
                voice->volume_left = (pan == 0u) ? 0x3fffu : 0u;
                voice->volume_right = (pan == 1u) ? 0x3fffu : 0u;
                voice->volume_sweep_left.level = (pan == 0u) ? 0x7ffe : 0;
                voice->volume_sweep_right.level = (pan == 1u) ? 0x7ffe : 0;
                for (unsigned sample = 0u; sample < 8u; ++sample)
                    voice->decoded_samples[sample] = 12000;
            }
            assert(psx_spu_mix_block(&spu, stereo_block, 8u, &stereo_frames));
            assert(stereo_frames == 8u);
            {
                bool heard = false;
                for (unsigned frame = 0u; frame < stereo_frames; ++frame) {
                    const int16_t left = stereo_block[frame * 2u];
                    const int16_t right = stereo_block[frame * 2u + 1u];
                    if (pan == 0u) {
                        assert(right == 0);
                        heard = heard || left > 0;
                    } else {
                        assert(left == 0);
                        heard = heard || right > 0;
                    }
                }
                assert(heard);
            }
        }
    }

    /* Rendering the same timeline in different host block sizes must be
     * sample-identical and leave identical emulated voice state. */
    {
        PsxSpu split_spu;
        int16_t whole_pcm[32] = {0};
        int16_t split_pcm[32] = {0};
        size_t whole_frames = 0u;
        size_t split_frames = 0u;
        psx_spu_reset(&spu);
        spu.active_voices = 1u;
        spu.voices[0].pitch = 0x1000u;
        spu.voices[0].volume_left = 0x3fffu;
        spu.voices[0].volume_right = 0x3fffu;
        spu.voices[0].volume_sweep_left.level = 0x7ffe;
        spu.voices[0].volume_sweep_right.level = 0x7ffe;
        spu.voices[0].envelope_level = PSX_SPU_ENVELOPE_MAX;
        spu.voices[0].envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        spu.voices[0].block_valid = true;
        for (unsigned sample = 0u; sample < PSX_SPU_ADPCM_BLOCK_SAMPLES; ++sample)
            spu.voices[0].decoded_samples[sample] =
                (int16_t)(sample * 700u - 9000);

        /* Exercise the decimated reverb path while comparing host block
         * boundaries: EON routes voice 0 and the DSP cursor must advance
         * identically regardless of how the host requests PCM frames. */
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_REVERB_MASTER_ENABLE));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_ENABLE_LOW_OFFSET, 0x0001u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET, 0x0020u));
        split_spu = spu;
        assert(psx_spu_mix_block(&spu, whole_pcm, 16u, &whole_frames));
        assert(whole_frames == 16u);
        assert(psx_spu_mix_block(&split_spu, split_pcm, 3u, &split_frames));
        assert(split_frames == 3u);
        assert(psx_spu_mix_block(&split_spu, split_pcm + 6u, 5u, &split_frames));
        assert(split_frames == 5u);
        assert(psx_spu_mix_block(&split_spu, split_pcm + 16u, 8u, &split_frames));
        assert(split_frames == 8u);
        for (unsigned i = 0u; i < 32u; ++i)
            assert(split_pcm[i] == whole_pcm[i]);
        /* Compare the entire device state, including ADSR, noise and
         * reverb history, not only the active voice's playback cursor. */
        assert(memcmp(&split_spu, &spu, sizeof(spu)) == 0);
        /* Eight 22.05 kHz DSP steps must advance the work-area cursor
         * by two bytes each: this proves the reverb engine actually ran. */
        assert(spu.reverb_buffer_address == 0x110u);
    }

    /* CD/XA input obeys SPUCNT enable/reverb routing and signed Q15 AVOL. */
    {
        int16_t l = 0, r = 0;
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x2000u));

        /* CD input is consumed but inaudible while ATTR bit 0 is clear. */
        assert(psx_spu_push_cd_audio_sample(&spu, 12000, -12000));
        assert(!psx_spu_mix_sample(&spu, &l, &r));
        assert(l == 0 && r == 0 && !spu.cd_audio_pending);

        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_CD_AUDIO_ENABLE));
        assert(psx_spu_push_cd_audio_sample(&spu, 12000, -12000));
        assert(!psx_spu_push_cd_audio_sample(&spu, 1, 1));
        assert(psx_spu_mix_sample(&spu, &l, &r));
        assert(l > 0 && r < 0 && l > -r);
        assert(l > 5900 && l < 6100);
        assert(r < -2900 && r > -3100);
        assert(!spu.cd_audio_pending);
        assert(!psx_spu_mix_sample(&spu, &l, &r));
        assert(l == 0 && r == 0);

        /* ATTR bit 2 sends the enabled CD input into the reverb FIR path. */
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE | PSX_SPU_CD_AUDIO_REVERB_ENABLE |
            PSX_SPU_REVERB_MASTER_ENABLE));
        assert(psx_spu_push_cd_audio_sample(&spu, 10000, 8000));
        assert(psx_spu_mix_sample(&spu, &l, &r));
        assert(spu.reverb_input_history_left[0] != 0);
        assert(spu.reverb_input_history_right[0] != 0);

        /* AVOL is signed: negative gain reverses CD input phase. */
        psx_spu_reset(&spu);
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0xc000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x4000u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_CONTROL_OFFSET, PSX_SPU_CD_AUDIO_ENABLE));
        assert(psx_spu_push_cd_audio_sample(&spu, 10000, 10000));
        assert(psx_spu_mix_sample(&spu, &l, &r));
        assert(l < 0 && r > 0);
        assert(!psx_spu_push_cd_audio_sample(NULL, 1, 1));
    }

    /* Reset clears registers, RAM and transfer position. */
    psx_spu_reset(&spu);
    assert(spu.transfer_address == 0u);
    assert(psx_spu_active_voice_mask(&spu) == 0u);
    assert(spu.voices[0].volume_left == 0u);
    assert(spu.voices[0].pitch == 0u);
    assert(spu.voices[0].adsr1 == 0u);
    assert(spu.voices[23].volume_left == 0u);
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR, &value));
    assert(value == 0u);
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x9876u));
    assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0u));
    assert(psx_spu_read16(&spu, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &value));
    assert(value == 0x9876u);

    assert(!psx_spu_read16(&spu, PSX_SPU_BASE_ADDR + 1u, &value));
    assert(!psx_spu_read16(&spu, 0x1f801800u, &value));
    puts("DreamPSX SPU register/RAM tests: OK");
    return 0;
}
