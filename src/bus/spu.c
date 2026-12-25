#include "dreampsx/spu.h"

#include <limits.h>
#include <string.h>

static bool register_offset(uint32_t address, uint32_t *offset)
{
    if (address < PSX_SPU_BASE_ADDR ||
        address >= PSX_SPU_BASE_ADDR + PSX_SPU_REGISTER_BYTES)
        return false;
    *offset = address - PSX_SPU_BASE_ADDR;
    return true;
}

static uint16_t load_le16(const uint8_t *bytes)
{
    return (uint16_t)((uint16_t)bytes[0] |
                      ((uint16_t)bytes[1] << 8u));
}

static void spu_check_irq_address(PsxSpu *spu, uint32_t address)
{
    const uint32_t irq_address = ((uint32_t)load_le16(&spu->registers[
        PSX_SPU_IRQ_ADDRESS_OFFSET]) * 8u) & (PSX_SPU_RAM_BYTES - 1u);
    if ((spu->control & PSX_SPU_IRQ_ENABLE) != 0u &&
        (address & (PSX_SPU_RAM_BYTES - 1u)) == irq_address)
        spu->irq_event_pending = true;
}

bool psx_spu_take_irq_event(PsxSpu *spu)
{
    bool pending;
    if (!spu || !spu->initialized) return false;
    pending = spu->irq_event_pending;
    spu->irq_event_pending = false;
    return pending;
}

static void store_le16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8u);
}

bool psx_spu_init(PsxSpu *spu)
{
    if (!spu) return false;
    memset(spu, 0, sizeof(*spu));
    spu->initialized = true;
    spu->noise_level = 1u;
    return true;
}

void psx_spu_reset(PsxSpu *spu)
{
    if (!spu || !spu->initialized) return;
    memset(spu->registers, 0, sizeof(spu->registers));
    memset(spu->voices, 0, sizeof(spu->voices));
    memset(spu->ram, 0, sizeof(spu->ram));
    spu->transfer_address = 0u;
    spu->reverb_buffer_address = 0u;
    spu->active_voices = 0u;
    spu->noise_timer = 0;
    spu->noise_level = 1u;
    spu->reverb_sample_phase = false;
    spu->reverb_silent_count = 0u;
    memset(spu->reverb_input_history_left, 0,
           sizeof(spu->reverb_input_history_left));
    memset(spu->reverb_input_history_right, 0,
           sizeof(spu->reverb_input_history_right));
    memset(spu->reverb_output_history_left, 0,
           sizeof(spu->reverb_output_history_left));
    memset(spu->reverb_output_history_right, 0,
           sizeof(spu->reverb_output_history_right));
    spu->reverb_input_history_index = 0u;
    spu->reverb_output_history_index = 0u;
    spu->control = 0u;
    spu->cd_audio_left = 0;
    spu->cd_audio_right = 0;
    spu->cd_audio_pending = false;
    spu->irq_event_pending = false;
    memset(spu->fifo, 0, sizeof(spu->fifo));
    spu->fifo_read_index = 0u;
    spu->fifo_write_index = 0u;
    spu->fifo_count = 0u;
}

bool psx_spu_fifo_push(PsxSpu *spu, uint16_t value)
{
    if (!spu || !spu->initialized || spu->fifo_count >= PSX_SPU_FIFO_CAPACITY)
        return false;
    spu->fifo[spu->fifo_write_index] = value;
    spu->fifo_write_index = (uint8_t)((spu->fifo_write_index + 1u) % PSX_SPU_FIFO_CAPACITY);
    ++spu->fifo_count;
    return true;
}

bool psx_spu_fifo_pop(PsxSpu *spu, uint16_t *value)
{
    if (!spu || !spu->initialized || !value || spu->fifo_count == 0u)
        return false;
    *value = spu->fifo[spu->fifo_read_index];
    spu->fifo_read_index = (uint8_t)((spu->fifo_read_index + 1u) % PSX_SPU_FIFO_CAPACITY);
    --spu->fifo_count;
    return true;
}

uint8_t psx_spu_fifo_count(const PsxSpu *spu)
{
    return spu && spu->initialized ? spu->fifo_count : 0u;
}

bool psx_spu_fifo_dma_request(const PsxSpu *spu, bool ram_to_spu)
{
    if (!spu || !spu->initialized) return false;
    /* DMA-write requests data while the input FIFO has free space;
     * DMA-read requests data while the output FIFO contains any halfword. */
    return ram_to_spu ? spu->fifo_count < PSX_SPU_FIFO_CAPACITY :
                        spu->fifo_count != 0u;
}

bool psx_spu_fifo_service(PsxSpu *spu, size_t max_words,
                          size_t *words_transferred)
{
    size_t transferred = 0u;
    unsigned transfer_mode;

    if (words_transferred) *words_transferred = 0u;
    if (!spu || !spu->initialized || !words_transferred)
        return false;

    transfer_mode = (spu->control >> 4u) & 3u;
    if (transfer_mode != 2u && transfer_mode != 3u)
        return false;

    while (transferred < max_words) {
        const uint32_t ram_address = spu->transfer_address &
                                     (PSX_SPU_RAM_BYTES - 1u);
        if (transfer_mode == 2u) {
            uint16_t value;
            if (!psx_spu_fifo_pop(spu, &value))
                break;
            spu_check_irq_address(spu, ram_address);
            store_le16(&spu->ram[ram_address], value);
        } else {
            spu_check_irq_address(spu, ram_address);
            const uint16_t value = load_le16(&spu->ram[ram_address]);
            if (!psx_spu_fifo_push(spu, value))
                break;
        }
        spu->transfer_address = (ram_address + 2u) &
                                (PSX_SPU_RAM_BYTES - 1u);
        ++transferred;
    }

    *words_transferred = transferred;
    return true;
}

bool psx_spu_read16(PsxSpu *spu, uint32_t address, uint16_t *value)
{
    uint32_t offset;
    if (!spu || !spu->initialized || !value ||
        (address & 1u) != 0u || !register_offset(address, &offset))
        return false;

    if (offset == PSX_SPU_KEY_ON_LOW_OFFSET ||
        offset == PSX_SPU_KEY_ON_HIGH_OFFSET ||
        offset == PSX_SPU_KEY_OFF_LOW_OFFSET ||
        offset == PSX_SPU_KEY_OFF_HIGH_OFFSET) {
        *value = 0u; /* Key registers are write-only. */
        return true;
    }
    if (offset == PSX_SPU_CONTROL_OFFSET) {
        *value = spu->control;
        return true;
    }
    if (offset == PSX_SPU_STATUS_OFFSET) {
        const unsigned transfer_mode = (spu->control >> 4u) & 3u;
        uint16_t status = (uint16_t)(spu->control &
                                     PSX_SPU_STATUS_MODE_MASK);
        /* SPUSTAT bit 7 mirrors SPUCNT bit 5. The direction-specific
         * request outputs are separate bits 8 (DMA write) and 9 (DMA read). */
        if ((spu->control & 0x0020u) != 0u)
            status |= PSX_SPU_STATUS_DMA_REQUEST;
        if (transfer_mode == 2u && psx_spu_fifo_dma_request(spu, true))
            status |= PSX_SPU_STATUS_DMA_WRITE_REQUEST;
        if (transfer_mode == 3u && psx_spu_fifo_dma_request(spu, false))
            status |= PSX_SPU_STATUS_DMA_READ_REQUEST;
        *value = status;
        return true;
    }
    if (offset < PSX_SPU_VOICE_COUNT * PSX_SPU_VOICE_REGISTER_BYTES &&
        (offset % PSX_SPU_VOICE_REGISTER_BYTES) ==
            PSX_SPU_VOICE_CURRENT_VOLUME_OFFSET) {
        *value = spu->voices[offset / PSX_SPU_VOICE_REGISTER_BYTES].envelope_level;
        return true;
    }
    if (offset == PSX_SPU_TRANSFER_DATA_OFFSET) {
        const unsigned transfer_mode = (spu->control >> 4u) & 3u;
        if (transfer_mode == 3u) {
            /* DMA-read mode exposes the output FIFO to the CPU data port. */
            if (!psx_spu_fifo_pop(spu, value)) *value = 0u;
            return true;
        }
        if (transfer_mode == 2u) {
            *value = 0u;
            return true;
        }
        const uint32_t ram_address = spu->transfer_address &
                                     (PSX_SPU_RAM_BYTES - 1u);
        spu_check_irq_address(spu, ram_address);
        *value = load_le16(&spu->ram[ram_address]);
        spu->transfer_address = (ram_address + 2u) &
                                (PSX_SPU_RAM_BYTES - 1u);
        return true;
    }
    *value = load_le16(&spu->registers[offset]);
    return true;
}

bool psx_spu_write16(PsxSpu *spu, uint32_t address, uint16_t value)
{
    uint32_t offset;
    if (!spu || !spu->initialized || (address & 1u) != 0u ||
        !register_offset(address, &offset))
        return false;

    if (offset == PSX_SPU_STATUS_OFFSET)
        return true; /* Read-only status register in this initial model. */

    if (offset == PSX_SPU_KEY_ON_LOW_OFFSET ||
        offset == PSX_SPU_KEY_ON_HIGH_OFFSET) {
        const uint32_t mask = offset == PSX_SPU_KEY_ON_LOW_OFFSET ?
            (uint32_t)value : ((uint32_t)(value & 0x00ffu) << 16u);
        for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i) {
            if ((mask & (1u << i)) == 0u) continue;
            PsxSpuVoice *voice = &spu->voices[i];
            psx_spu_adpcm_reset(&voice->adpcm_state);
            voice->playback_address =
                ((uint32_t)voice->start_address * 8u) &
                (PSX_SPU_RAM_BYTES - 1u);
            voice->sample_index = 0u;
            voice->block_flags = 0u;
            voice->pitch_phase = 0u;
            voice->current_sample = 0;
            voice->current_sample_valid = false;
            voice->envelope_level = 0u;
            voice->envelope_counter = 0u;
            voice->envelope_phase = PSX_SPU_ADSR_ATTACK;
            voice->current_volume = 0u;
            voice->block_valid = false;
        }
        spu->active_voices |= mask;
        return true;
    }
    if (offset == PSX_SPU_KEY_OFF_LOW_OFFSET ||
        offset == PSX_SPU_KEY_OFF_HIGH_OFFSET) {
        const uint32_t mask = offset == PSX_SPU_KEY_OFF_LOW_OFFSET ?
            (uint32_t)value : ((uint32_t)(value & 0x00ffu) << 16u);
        for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i) {
            if ((mask & (1u << i)) == 0u) continue;
            PsxSpuVoice *voice = &spu->voices[i];
            voice->block_valid = false;
            voice->current_sample_valid = false;
            voice->envelope_counter = 0u;
            if (voice->envelope_level == 0u) {
                voice->envelope_phase = PSX_SPU_ADSR_OFF;
                spu->active_voices &= ~(1u << i);
            } else {
                voice->envelope_phase = PSX_SPU_ADSR_RELEASE;
            }
        }
        return true;
    }
    if (offset == PSX_SPU_REVERB_WORK_AREA_START_OFFSET) {
        store_le16(&spu->registers[offset], value);
        spu->reverb_buffer_address =
            ((uint32_t)value * PSX_SPU_REVERB_ADDRESS_UNIT_BYTES) &
            PSX_SPU_REVERB_BUFFER_END_ADDRESS;
        return true;
    }
    if (offset == PSX_SPU_CONTROL_OFFSET) {
        spu->control = value;
        store_le16(&spu->registers[offset], value);
        return true;
    }
    if (offset < PSX_SPU_VOICE_COUNT * PSX_SPU_VOICE_REGISTER_BYTES) {
        const unsigned voice_index = offset / PSX_SPU_VOICE_REGISTER_BYTES;
        const unsigned voice_offset = offset % PSX_SPU_VOICE_REGISTER_BYTES;
        PsxSpuVoice *voice = &spu->voices[voice_index];
        switch (voice_offset) {
        case 0x00u:
            voice->volume_left = value;
            if ((value & 0x8000u) == 0u) {
                voice->volume_sweep_left.level = (int16_t)(value << 1u);
                voice->volume_sweep_left.counter = 0u;
            }
            break;
        case 0x02u:
            voice->volume_right = value;
            if ((value & 0x8000u) == 0u) {
                voice->volume_sweep_right.level = (int16_t)(value << 1u);
                voice->volume_sweep_right.counter = 0u;
            }
            break;
        case 0x04u: voice->pitch = value; break;
        case 0x06u: voice->start_address = value; break;
        case 0x08u: voice->adsr1 = value; break;
        case 0x0au: voice->adsr2 = value; break;
        case 0x0cu: return true; /* Current volume is read-only. */
        case 0x0eu: voice->repeat_address = value; break;
        default: return false;
        }
        store_le16(&spu->registers[offset], value);
        return true;
    }

    if (offset == PSX_SPU_TRANSFER_ADDR_OFFSET) {
        store_le16(&spu->registers[offset], value);
        spu->transfer_address =
            ((uint32_t)value * 8u) & (PSX_SPU_RAM_BYTES - 1u);
        return true;
    }
    if (offset == PSX_SPU_TRANSFER_DATA_OFFSET) {
        const unsigned transfer_mode = (spu->control >> 4u) & 3u;
        if (transfer_mode == 2u) {
            /* DMA-write mode stages CPU writes in the same transfer FIFO. */
            (void)psx_spu_fifo_push(spu, value);
            return true;
        }
        if (transfer_mode == 3u)
            return true;
        const uint32_t ram_address = spu->transfer_address &
                                     (PSX_SPU_RAM_BYTES - 1u);
        spu_check_irq_address(spu, ram_address);
        store_le16(&spu->ram[ram_address], value);
        spu->transfer_address = (ram_address + 2u) &
                                (PSX_SPU_RAM_BYTES - 1u);
        return true;
    }

    if (offset == PSX_SPU_MASTER_VOLUME_LEFT_OFFSET &&
        (value & 0x8000u) == 0u) {
        spu->master_volume_sweep_left.level = (int16_t)(value << 1u);
        spu->master_volume_sweep_left.counter = 0u;
    } else if (offset == PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET &&
               (value & 0x8000u) == 0u) {
        spu->master_volume_sweep_right.level = (int16_t)(value << 1u);
        spu->master_volume_sweep_right.counter = 0u;
    }
    store_le16(&spu->registers[offset], value);
    return true;
}

bool psx_spu_voice_next_sample(PsxSpu *spu, unsigned voice_index,
                               int16_t *sample)
{
    PsxSpuVoice *voice;
    uint8_t block[PSX_SPU_ADPCM_BLOCK_BYTES];
    if (!spu || !spu->initialized || !sample ||
        voice_index >= PSX_SPU_VOICE_COUNT ||
        (spu->active_voices & (1u << voice_index)) == 0u)
        return false;

    voice = &spu->voices[voice_index];
    if (!voice->block_valid ||
        voice->sample_index >= PSX_SPU_ADPCM_BLOCK_SAMPLES) {
        const uint32_t block_address = voice->playback_address;
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; ++i) {
            const uint32_t byte_address = (block_address + i) &
                                          (PSX_SPU_RAM_BYTES - 1u);
            spu_check_irq_address(spu, byte_address);
            block[i] = spu->ram[(block_address + i) &
                                (PSX_SPU_RAM_BYTES - 1u)];
        }
        if (!psx_spu_adpcm_decode_block(&voice->adpcm_state, block,
                                        voice->decoded_samples,
                                        &voice->block_flags)) {
            spu->active_voices &= ~(1u << voice_index);
            voice->block_valid = false;
            return false;
        }
        /* ADPCM flag bit 1 marks a loop-start block. The SPU captures
         * its address in the voice repeat-address register (8-byte units). */
        if ((voice->block_flags & 0x02u) != 0u) {
            voice->repeat_address = (uint16_t)(block_address / 8u);
            store_le16(&spu->registers[
                voice_index * PSX_SPU_VOICE_REGISTER_BYTES + 0x0eu],
                voice->repeat_address);
        }
        voice->playback_address = (block_address +
            PSX_SPU_ADPCM_BLOCK_BYTES) & (PSX_SPU_RAM_BYTES - 1u);
        voice->sample_index = 0u;
        voice->block_valid = true;
    }

    *sample = voice->decoded_samples[voice->sample_index++];
    if (voice->sample_index == PSX_SPU_ADPCM_BLOCK_SAMPLES &&
        (voice->block_flags & 0x01u) != 0u) {
        voice->block_valid = false;
        if ((voice->block_flags & 0x04u) != 0u) {
            /* End + repeat: restart from the programmed/captured loop
             * address on the next source-sample request. */
            voice->playback_address =
                ((uint32_t)voice->repeat_address * 8u) &
                (PSX_SPU_RAM_BYTES - 1u);
            voice->sample_index = 0u;
        } else {
            spu->active_voices &= ~(1u << voice_index);
        }
    }
    return true;
}

static void adsr_rate_parameters(const PsxSpuVoice *voice,
                                  PsxSpuAdsrPhase phase,
                                  unsigned *shift, unsigned *step,
                                  bool *exponential, bool *decreasing)
{
    switch (phase) {
    case PSX_SPU_ADSR_ATTACK: {
        const unsigned rate = (voice->adsr1 >> 8u) & 0x7fu;
        *shift = rate >> 2u;
        *step = rate & 3u;
        *exponential = (voice->adsr1 & 0x8000u) != 0u;
        *decreasing = false;
        break;
    }
    case PSX_SPU_ADSR_DECAY:
        *shift = (voice->adsr1 >> 4u) & 0x0fu;
        *step = 0u; /* Fixed -8 decrement. */
        *exponential = true;
        *decreasing = true;
        break;
    case PSX_SPU_ADSR_SUSTAIN: {
        const unsigned rate = (voice->adsr2 >> 6u) & 0x7fu;
        *shift = rate >> 2u;
        *step = rate & 3u;
        *exponential = (voice->adsr2 & 0x8000u) != 0u;
        *decreasing = (voice->adsr2 & 0x4000u) != 0u;
        break;
    }
    case PSX_SPU_ADSR_RELEASE:
        *shift = voice->adsr2 & 0x1fu;
        *step = 0u; /* Fixed -8 decrement. */
        *exponential = (voice->adsr2 & 0x0020u) != 0u;
        *decreasing = true;
        break;
    default:
        *shift = 31u;
        *step = 3u;
        *exponential = false;
        *decreasing = true;
        break;
    }
}

bool psx_spu_voice_envelope_tick(PsxSpu *spu, unsigned voice_index,
                                 uint16_t *level)
{
    PsxSpuVoice *voice;
    unsigned shift, step_value;
    bool exponential, decreasing;
    int32_t step;
    uint32_t counter_increment;
    uint32_t counter;

    if (!spu || !spu->initialized || voice_index >= PSX_SPU_VOICE_COUNT)
        return false;
    voice = &spu->voices[voice_index];
    if ((spu->active_voices & (1u << voice_index)) == 0u ||
        voice->envelope_phase == PSX_SPU_ADSR_OFF) {
        if (level) *level = voice->envelope_level;
        return false;
    }

    if (voice->envelope_phase == PSX_SPU_ADSR_ATTACK &&
        voice->envelope_level >= PSX_SPU_ENVELOPE_MAX)
        voice->envelope_phase = PSX_SPU_ADSR_DECAY;
    if (voice->envelope_phase == PSX_SPU_ADSR_DECAY &&
        voice->envelope_level <=
            (uint16_t)(((voice->adsr1 & 0x0fu) + 1u) << 11u))
        voice->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
    if (voice->envelope_phase == PSX_SPU_ADSR_RELEASE &&
        voice->envelope_level == 0u) {
        voice->envelope_phase = PSX_SPU_ADSR_OFF;
        spu->active_voices &= ~(1u << voice_index);
        if (level) *level = 0u;
        return false;
    }

    adsr_rate_parameters(voice, voice->envelope_phase, &shift,
                         &step_value, &exponential, &decreasing);
    step = (int32_t)(7u - step_value);
    if (decreasing) step = ~step;
    step *= (int32_t)(1u << ((shift < 11u) ? (11u - shift) : 0u));
    counter_increment = 0x8000u >> ((shift > 11u) ? (shift - 11u) : 0u);

    if (exponential && !decreasing &&
        voice->envelope_level > 0x6000u) {
        if (shift < 10u) step >>= 2;
        else if (shift >= 11u) counter_increment >>= 2u;
        else {
            step >>= 1;
            counter_increment >>= 1u;
        }
    } else if (exponential && decreasing) {
        step = (step * (int32_t)voice->envelope_level) / 0x8000;
    }

    if ((step_value | (shift << 2u)) != 0x7fu &&
        counter_increment == 0u)
        counter_increment = 1u;
    counter = ((uint32_t)voice->envelope_counter +
               counter_increment) & 0xffffu;
    voice->envelope_counter = (uint16_t)counter;

    if ((counter & 0x8000u) != 0u) {
        int32_t next = (int32_t)voice->envelope_level + step;
        if (!decreasing && next > (int32_t)PSX_SPU_ENVELOPE_MAX)
            next = (int32_t)PSX_SPU_ENVELOPE_MAX;
        if (decreasing && next < 0) next = 0;
        if (voice->envelope_phase == PSX_SPU_ADSR_DECAY) {
            const int32_t sustain =
                (int32_t)(((voice->adsr1 & 0x0fu) + 1u) << 11u);
            if (next < sustain) next = sustain;
        }
        voice->envelope_level = (uint16_t)next;
    }

    if (voice->envelope_phase == PSX_SPU_ADSR_ATTACK &&
        voice->envelope_level == PSX_SPU_ENVELOPE_MAX)
        voice->envelope_phase = PSX_SPU_ADSR_DECAY;
    if (voice->envelope_phase == PSX_SPU_ADSR_DECAY &&
        voice->envelope_level <=
            (uint16_t)(((voice->adsr1 & 0x0fu) + 1u) << 11u))
        voice->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
    if (voice->envelope_phase == PSX_SPU_ADSR_RELEASE &&
        voice->envelope_level == 0u) {
        voice->envelope_phase = PSX_SPU_ADSR_OFF;
        spu->active_voices &= ~(1u << voice_index);
    }

    voice->current_volume = voice->envelope_level;
    if (level) *level = voice->envelope_level;
    return voice->envelope_phase != PSX_SPU_ADSR_OFF;
}

uint16_t psx_spu_voice_effective_pitch(const PsxSpu *spu,
                                          unsigned voice_index)
{
    const PsxSpuVoice *voice;
    uint32_t step;
    uint32_t modulation_mask;

    if (!spu || !spu->initialized || voice_index >= PSX_SPU_VOICE_COUNT)
        return 0u;
    voice = &spu->voices[voice_index];
    if (voice_index != 0u) {
        const uint16_t pmon_low = load_le16(
            &spu->registers[PSX_SPU_PITCH_MOD_LOW_OFFSET]);
        const uint16_t pmon_high = load_le16(
            &spu->registers[PSX_SPU_PITCH_MOD_HIGH_OFFSET]);
        modulation_mask = (uint32_t)pmon_low |
                          ((uint32_t)pmon_high << 16u);
        if ((modulation_mask & (1u << voice_index)) != 0u) {
            const int32_t factor =
                (int32_t)spu->voices[voice_index - 1u].output_sample + 0x8000;
            const int32_t signed_pitch = (int16_t)voice->pitch;
            const int32_t modulated = (signed_pitch * factor) >> 15;
            step = (uint16_t)modulated;
        } else {
            step = voice->pitch;
        }
    } else {
        step = voice->pitch;
    }
    if (step > 0x3fffu)
        step = 0x4000u;
    return (uint16_t)step;
}

static const int16_t spu_gauss_table[512] = {
    -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001,
    -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0001,
    0x0001, 0x0001, 0x0001, 0x0002, 0x0002, 0x0002, 0x0003, 0x0003,
    0x0003, 0x0004, 0x0004, 0x0005, 0x0005, 0x0006, 0x0007, 0x0007,
    0x0008, 0x0009, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E,
    0x000F, 0x0010, 0x0011, 0x0012, 0x0013, 0x0015, 0x0016, 0x0018,
    0x0019, 0x001B, 0x001C, 0x001E, 0x0020, 0x0021, 0x0023, 0x0025,
    0x0027, 0x0029, 0x002C, 0x002E, 0x0030, 0x0033, 0x0035, 0x0038,
    0x003A, 0x003D, 0x0040, 0x0043, 0x0046, 0x0049, 0x004D, 0x0050,
    0x0054, 0x0057, 0x005B, 0x005F, 0x0063, 0x0067, 0x006B, 0x006F,
    0x0074, 0x0078, 0x007D, 0x0082, 0x0087, 0x008C, 0x0091, 0x0096,
    0x009C, 0x00A1, 0x00A7, 0x00AD, 0x00B3, 0x00BA, 0x00C0, 0x00C7,
    0x00CD, 0x00D4, 0x00DB, 0x00E3, 0x00EA, 0x00F2, 0x00FA, 0x0101,
    0x010A, 0x0112, 0x011B, 0x0123, 0x012C, 0x0135, 0x013F, 0x0148,
    0x0152, 0x015C, 0x0166, 0x0171, 0x017B, 0x0186, 0x0191, 0x019C,
    0x01A8, 0x01B4, 0x01C0, 0x01CC, 0x01D9, 0x01E5, 0x01F2, 0x0200,
    0x020D, 0x021B, 0x0229, 0x0237, 0x0246, 0x0255, 0x0264, 0x0273,
    0x0283, 0x0293, 0x02A3, 0x02B4, 0x02C4, 0x02D6, 0x02E7, 0x02F9,
    0x030B, 0x031D, 0x0330, 0x0343, 0x0356, 0x036A, 0x037E, 0x0392,
    0x03A7, 0x03BC, 0x03D1, 0x03E7, 0x03FC, 0x0413, 0x042A, 0x0441,
    0x0458, 0x0470, 0x0488, 0x04A0, 0x04B9, 0x04D2, 0x04EC, 0x0506,
    0x0520, 0x053B, 0x0556, 0x0572, 0x058E, 0x05AA, 0x05C7, 0x05E4,
    0x0601, 0x061F, 0x063E, 0x065C, 0x067C, 0x069B, 0x06BB, 0x06DC,
    0x06FD, 0x071E, 0x0740, 0x0762, 0x0784, 0x07A7, 0x07CB, 0x07EF,
    0x0813, 0x0838, 0x085D, 0x0883, 0x08A9, 0x08D0, 0x08F7, 0x091E,
    0x0946, 0x096F, 0x0998, 0x09C1, 0x09EB, 0x0A16, 0x0A40, 0x0A6C,
    0x0A98, 0x0AC4, 0x0AF1, 0x0B1E, 0x0B4C, 0x0B7A, 0x0BA9, 0x0BD8,
    0x0C07, 0x0C38, 0x0C68, 0x0C99, 0x0CCB, 0x0CFD, 0x0D30, 0x0D63,
    0x0D97, 0x0DCB, 0x0E00, 0x0E35, 0x0E6B, 0x0EA1, 0x0ED7, 0x0F0F,
    0x0F46, 0x0F7F, 0x0FB7, 0x0FF1, 0x102A, 0x1065, 0x109F, 0x10DB,
    0x1116, 0x1153, 0x118F, 0x11CD, 0x120B, 0x1249, 0x1288, 0x12C7,
    0x1307, 0x1347, 0x1388, 0x13C9, 0x140B, 0x144D, 0x1490, 0x14D4,
    0x1517, 0x155C, 0x15A0, 0x15E6, 0x162C, 0x1672, 0x16B9, 0x1700,
    0x1747, 0x1790, 0x17D8, 0x1821, 0x186B, 0x18B5, 0x1900, 0x194B,
    0x1996, 0x19E2, 0x1A2E, 0x1A7B, 0x1AC8, 0x1B16, 0x1B64, 0x1BB3,
    0x1C02, 0x1C51, 0x1CA1, 0x1CF1, 0x1D42, 0x1D93, 0x1DE5, 0x1E37,
    0x1E89, 0x1EDC, 0x1F2F, 0x1F82, 0x1FD6, 0x202A, 0x207F, 0x20D4,
    0x2129, 0x217F, 0x21D5, 0x222C, 0x2282, 0x22DA, 0x2331, 0x2389,
    0x23E1, 0x2439, 0x2492, 0x24EB, 0x2545, 0x259E, 0x25F8, 0x2653,
    0x26AD, 0x2708, 0x2763, 0x27BE, 0x281A, 0x2876, 0x28D2, 0x292E,
    0x298B, 0x29E7, 0x2A44, 0x2AA1, 0x2AFF, 0x2B5C, 0x2BBA, 0x2C18,
    0x2C76, 0x2CD4, 0x2D33, 0x2D91, 0x2DF0, 0x2E4F, 0x2EAE, 0x2F0D,
    0x2F6C, 0x2FCC, 0x302B, 0x308B, 0x30EA, 0x314A, 0x31AA, 0x3209,
    0x3269, 0x32C9, 0x3329, 0x3389, 0x33E9, 0x3449, 0x34A9, 0x3509,
    0x3569, 0x35C9, 0x3629, 0x3689, 0x36E8, 0x3748, 0x37A8, 0x3807,
    0x3867, 0x38C6, 0x3926, 0x3985, 0x39E4, 0x3A43, 0x3AA2, 0x3B00,
    0x3B5F, 0x3BBD, 0x3C1B, 0x3C79, 0x3CD7, 0x3D35, 0x3D92, 0x3DEF,
    0x3E4C, 0x3EA9, 0x3F05, 0x3F62, 0x3FBD, 0x4019, 0x4074, 0x40D0,
    0x412A, 0x4185, 0x41DF, 0x4239, 0x4292, 0x42EB, 0x4344, 0x439C,
    0x43F4, 0x444C, 0x44A3, 0x44FA, 0x4550, 0x45A6, 0x45FC, 0x4651,
    0x46A6, 0x46FA, 0x474E, 0x47A1, 0x47F4, 0x4846, 0x4898, 0x48E9,
    0x493A, 0x498A, 0x49D9, 0x4A29, 0x4A77, 0x4AC5, 0x4B13, 0x4B5F,
    0x4BAC, 0x4BF7, 0x4C42, 0x4C8D, 0x4CD7, 0x4D20, 0x4D68, 0x4DB0,
    0x4DF7, 0x4E3E, 0x4E84, 0x4EC9, 0x4F0E, 0x4F52, 0x4F95, 0x4FD7,
    0x5019, 0x505A, 0x509A, 0x50DA, 0x5118, 0x5156, 0x5194, 0x51D0,
    0x520C, 0x5247, 0x5281, 0x52BA, 0x52F3, 0x532A, 0x5361, 0x5397,
    0x53CC, 0x5401, 0x5434, 0x5467, 0x5499, 0x54CA, 0x54FA, 0x5529,
    0x5558, 0x5585, 0x55B2, 0x55DE, 0x5609, 0x5632, 0x565B, 0x5684,
    0x56AB, 0x56D1, 0x56F6, 0x571B, 0x573E, 0x5761, 0x5782, 0x57A3,
    0x57C3, 0x57E2, 0x57FF, 0x581C, 0x5838, 0x5853, 0x586D, 0x5886,
    0x589E, 0x58B5, 0x58CB, 0x58E0, 0x58F4, 0x5907, 0x5919, 0x592A,
    0x593A, 0x5949, 0x5958, 0x5965, 0x5971, 0x597C, 0x5986, 0x598F,
    0x5997, 0x599E, 0x59A4, 0x59A9, 0x59AD, 0x59B0, 0x59B2, 0x59B3

};

int16_t psx_spu_gaussian_interpolate(const int16_t samples[4],
                                     uint16_t phase)
{
    const unsigned index = (phase >> 4u) & 0xffu;
    const unsigned coefficient_indices[4] = {
        0x0ffu - index, 0x1ffu - index, 0x100u + index, index
    };
    int32_t result = 0;
    if (!samples) return 0;
    for (unsigned tap = 0u; tap < 4u; ++tap)
        result += ((int32_t)samples[tap] *
                   spu_gauss_table[coefficient_indices[tap]]) >> 15;
    if (result > INT16_MAX) return INT16_MAX;
    if (result < INT16_MIN) return INT16_MIN;
    return (int16_t)result;
}

bool psx_spu_voice_render_sample(PsxSpu *spu, unsigned voice_index,
                                 int16_t *sample)
{
    PsxSpuVoice *voice;
    uint32_t phase;

    if (!spu || !spu->initialized || !sample ||
        voice_index >= PSX_SPU_VOICE_COUNT ||
        (spu->active_voices & (1u << voice_index)) == 0u)
        return false;

    voice = &spu->voices[voice_index];
    if (!voice->current_sample_valid) {
        if (!psx_spu_voice_next_sample(spu, voice_index,
                                       &voice->current_sample))
            return false;
        voice->sample_history[0] = 0;
        voice->sample_history[1] = 0;
        voice->sample_history[2] = 0;
        voice->sample_history[3] = voice->current_sample;
        voice->current_sample_valid = true;
    }

    /* The 12-bit pitch accumulator selects one of 256 Gaussian phases.
     * Keep all four taps live while crossing ADPCM block boundaries. */
    *sample = psx_spu_gaussian_interpolate(voice->sample_history,
                                           voice->pitch_phase);
    phase = (uint32_t)voice->pitch_phase +
            psx_spu_voice_effective_pitch(spu, voice_index);
    while (phase >= 0x1000u) {
        phase -= 0x1000u;
        int16_t next_sample;
        if (!psx_spu_voice_next_sample(spu, voice_index, &next_sample)) {
            voice->current_sample_valid = false;
            return false;
        }
        voice->sample_history[0] = voice->sample_history[1];
        voice->sample_history[1] = voice->sample_history[2];
        voice->sample_history[2] = voice->sample_history[3];
        voice->sample_history[3] = next_sample;
        voice->current_sample = next_sample;
    }
    voice->pitch_phase = (uint16_t)phase;
    return true;
}


bool psx_spu_volume_sweep_tick(uint16_t control,
                               PsxSpuVolumeSweep *sweep)
{
    const bool sweep_mode = (control & 0x8000u) != 0u;
    const bool exponential = (control & 0x4000u) != 0u;
    const bool decreasing = (control & 0x2000u) != 0u;
    const bool negative_phase = (control & 0x1000u) != 0u;
    const unsigned shift = (control >> 2u) & 0x1fu;
    const unsigned step_value = control & 3u;
    int32_t step;
    uint32_t increment;
    uint32_t counter;

    if (!sweep)
        return false;
    if (!sweep_mode) {
        sweep->level = (int16_t)(control << 1u);
        sweep->counter = 0u;
        return true;
    }

    /* The sweep generator clocks once per 44.1 kHz output sample. Its
     * divider and step encoding match the documented SPU ADSR rate unit. */
    step = (int32_t)(7u - step_value);
    if (decreasing != negative_phase)
        step = ~step;
    step *= (int32_t)(1u << ((shift < 11u) ? (11u - shift) : 0u));
    increment = 0x8000u >> ((shift > 11u) ? (shift - 11u) : 0u);

    if (exponential && !decreasing &&
        (negative_phase ? sweep->level < -0x6000 :
                          sweep->level > 0x6000)) {
        if (shift < 10u) step >>= 2;
        else if (shift >= 11u) increment >>= 2u;
        else {
            step >>= 1;
            increment >>= 1u;
        }
    } else if (exponential && decreasing) {
        const int32_t magnitude = sweep->level < 0 ?
            -(int32_t)sweep->level : (int32_t)sweep->level;
        step = (step * magnitude) / 0x8000;
    }

    if ((step_value | (shift << 2u)) != 0x7fu && increment == 0u)
        increment = 1u;
    counter = ((uint32_t)sweep->counter + increment) & 0xffffu;
    sweep->counter = (uint16_t)counter;
    if ((counter & 0x8000u) != 0u) {
        int32_t next = (int32_t)sweep->level + step;
        if (decreasing) {
            if (negative_phase && next > 0) next = 0;
            if (!negative_phase && next < 0) next = 0;
        } else if (negative_phase) {
            if (next < INT16_MIN) next = INT16_MIN;
        } else if (next > INT16_MAX) {
            next = INT16_MAX;
        }
        sweep->level = (int16_t)next;
    }
    return true;
}

static int16_t clamp_audio_sample(int64_t sample)
{
    if (sample > 32767) return 32767;
    if (sample < -32768) return -32768;
    return (int16_t)sample;
}

static const int16_t reverb_fir_coefficients[PSX_SPU_REVERB_FIR_TAPS] = {
    -1, 0, 2, 0, -10, 0, 35, 0, -103, 0, 266, 0, -616, 0,
    1332, 0, -2960, 0, 10246, 16384, 10246, 0, -2960, 0,
    1332, 0, -616, 0, 266, 0, -103, 0, 35, 0, -10, 0, 2, 0, -1
};

static int16_t reverb_fir_push(
    int16_t history[PSX_SPU_REVERB_FIR_TAPS], uint8_t write_index,
    int16_t sample, unsigned gain)
{
    /* Filtre demi-bande : seules les prises paires et la prise centrale (19) sont non nulles.
     * Somme max |coef| * 32768 < 2^31 : accumulation 32 bits sans risque (pas de division 64 bits sur SH4). */
    int32_t accumulator = 0;
    int idx = (int)write_index;

    history[write_index] = sample;
    for (unsigned tap = 0u; tap < PSX_SPU_REVERB_FIR_TAPS; tap += 2u) {
        accumulator += (int32_t)history[idx] * reverb_fir_coefficients[tap];
        idx -= 2;
        if (idx < 0) idx += PSX_SPU_REVERB_FIR_TAPS;
    }
    {
        int c = (int)write_index - 19;
        if (c < 0) c += PSX_SPU_REVERB_FIR_TAPS;
        accumulator += (int32_t)history[c] * 16384;
    }
    accumulator = gain == 2u ? accumulator / 0x4000 : accumulator / 0x8000;
    if (accumulator > INT16_MAX) return INT16_MAX;
    if (accumulator < INT16_MIN) return INT16_MIN;
    return (int16_t)accumulator;
}

bool psx_spu_noise_tick(PsxSpu *spu, int16_t *sample)
{
    unsigned shift;
    unsigned step;
    if (!spu || !spu->initialized || !sample)
        return false;
    shift = (spu->control >> 10u) & 0x0fu;
    step = 4u + ((spu->control >> 8u) & 3u);

    /* The shared noise generator advances once per 44.1 kHz output frame.
     * Its timer can cross the threshold twice in one frame at high rates. */
    spu->noise_timer -= (int32_t)step;
    if (spu->noise_timer < 0) {
        const uint16_t level = spu->noise_level;
        const unsigned feedback = ((level >> 15u) ^ (level >> 12u) ^
                                   (level >> 11u) ^ (level >> 10u) ^ 1u) & 1u;
        spu->noise_level = (uint16_t)((level << 1u) | feedback);
        spu->noise_timer += (int32_t)(0x20000u >> shift);
        if (spu->noise_timer < 0)
            spu->noise_timer += (int32_t)(0x20000u >> shift);
    }
    *sample = (int16_t)spu->noise_level;
    return true;
}

bool psx_spu_push_cd_audio_sample(PsxSpu *spu, int16_t left, int16_t right)
{
    if (!spu || !spu->initialized || spu->cd_audio_pending) return false;
    spu->cd_audio_left = left;
    spu->cd_audio_right = right;
    spu->cd_audio_pending = true;
    return true;
}

bool psx_spu_mix_sample(PsxSpu *spu, int16_t *left, int16_t *right)
{
    int64_t mix_left = 0;
    int64_t mix_right = 0;
    int64_t reverb_input_left = 0;
    int64_t reverb_input_right = 0;
    int16_t wet_left = 0;
    int16_t wet_right = 0;
    int16_t filtered_wet_left;
    int16_t filtered_wet_right;
    bool produced = false;
    int16_t noise_sample = 0;

    if (!spu || !spu->initialized || !left || !right)
        return false;

    (void)psx_spu_noise_tick(spu, &noise_sample);
    if (spu->cd_audio_pending) {
        /* CD input has its own enable and reverb-send bits in SPUCNT.
         * AVOLL/AVOLR are signed Q15 values, not 7-bit unsigned gains. */
        if ((spu->control & PSX_SPU_CD_AUDIO_ENABLE) != 0u) {
            const int16_t volume_left = (int16_t)load_le16(
                &spu->registers[PSX_SPU_CD_VOLUME_LEFT_OFFSET]);
            const int16_t volume_right = (int16_t)load_le16(
                &spu->registers[PSX_SPU_CD_VOLUME_RIGHT_OFFSET]);
            const int32_t cd_left = (int32_t)(
                ((int64_t)spu->cd_audio_left * volume_left) / 32768);
            const int32_t cd_right = (int32_t)(
                ((int64_t)spu->cd_audio_right * volume_right) / 32768);

            mix_left += cd_left;
            mix_right += cd_right;
            if ((spu->control & PSX_SPU_CD_AUDIO_REVERB_ENABLE) != 0u) {
                reverb_input_left += cd_left;
                reverb_input_right += cd_right;
            }
            if (volume_left != 0 || volume_right != 0) produced = true;
        }
        /* The CD input sample is consumed on every SPU output tick even
         * when disabled, preventing stale samples from replaying later. */
        spu->cd_audio_left = 0;
        spu->cd_audio_right = 0;
        spu->cd_audio_pending = false;
    }
    for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i) {
        PsxSpuVoice *voice = &spu->voices[i];
        int16_t sample;
        uint16_t envelope;
        int32_t volume_left;
        int32_t volume_right;
        int32_t enveloped;

        voice->output_sample = 0;
        if ((voice->volume_left & 0x8000u) == 0u) {
            voice->volume_sweep_left.level = (int16_t)(voice->volume_left << 1u);
            voice->volume_sweep_left.counter = 0u;
        } else {
            (void)psx_spu_volume_sweep_tick(voice->volume_left, &voice->volume_sweep_left);
        }
        if ((voice->volume_right & 0x8000u) == 0u) {
            voice->volume_sweep_right.level = (int16_t)(voice->volume_right << 1u);
            voice->volume_sweep_right.counter = 0u;
        } else {
            (void)psx_spu_volume_sweep_tick(voice->volume_right, &voice->volume_sweep_right);
        }
        if ((spu->active_voices & (1u << i)) == 0u)
            continue;
        if (!psx_spu_voice_envelope_tick(spu, i, &envelope))
            continue;
        if ((load_le16(&spu->registers[i < 16u ?
                PSX_SPU_NOISE_ENABLE_LOW_OFFSET :
                PSX_SPU_NOISE_ENABLE_HIGH_OFFSET]) &
             (1u << (i & 15u))) != 0u) {
            sample = noise_sample;
        } else if (!psx_spu_voice_render_sample(spu, i, &sample)) {
            continue;
        }

        volume_left = voice->volume_sweep_left.level;
        volume_right = voice->volume_sweep_right.level;
        enveloped = ((int32_t)sample * (int32_t)envelope) / (int32_t)PSX_SPU_ENVELOPE_MAX;
        voice->output_sample = clamp_audio_sample(enveloped);
        {
            const int32_t voice_left = (int32_t)((enveloped * volume_left) / 32768);
            const int32_t voice_right = (int32_t)((enveloped * volume_right) / 32768);
            mix_left += voice_left;
            mix_right += voice_right;
            if ((load_le16(&spu->registers[
                    i < 16u ? PSX_SPU_REVERB_ENABLE_LOW_OFFSET :
                              PSX_SPU_REVERB_ENABLE_HIGH_OFFSET]) &
                 (1u << (i & 15u))) != 0u) {
                reverb_input_left += voice_left;
                reverb_input_right += voice_right;
            }
        }
        produced = true;
    }

    if (reverb_input_left == 0 && reverb_input_right == 0) {
        if (spu->reverb_silent_count < 0xffffu) spu->reverb_silent_count++;
    } else {
        spu->reverb_silent_count = 0u;
    }
    /* Reverb inactive depuis ~1 s (queue de reverb epuisee) : on saute tout le bloc, tres couteux. */
    if (spu->reverb_silent_count >= 44100u) {
        wet_left = 0; wet_right = 0;
        filtered_wet_left = 0; filtered_wet_right = 0;
    } else
    /* Both directions use the documented 39-tap half-band FIR. The input
     * is low-pass filtered at 44.1 kHz then decimated to 22.05 kHz. */
    {
        const uint8_t input_index = spu->reverb_input_history_index;
        const uint8_t output_index = spu->reverb_output_history_index;
        spu->reverb_sample_phase = !spu->reverb_sample_phase;

        const int16_t filtered_input_left = reverb_fir_push(
            spu->reverb_input_history_left, input_index,
            psx_spu_reverb_saturate((int32_t)reverb_input_left), 1u);
        const int16_t filtered_input_right = reverb_fir_push(
            spu->reverb_input_history_right, input_index,
            psx_spu_reverb_saturate((int32_t)reverb_input_right), 1u);
        spu->reverb_input_history_index = (uint8_t)(
            (input_index + 1u) % PSX_SPU_REVERB_FIR_TAPS);

        if (spu->reverb_sample_phase) {
            (void)psx_spu_reverb_process(spu, filtered_input_left,
                filtered_input_right, &wet_left, &wet_right);
        }

        /* Zero-stuff the 22.05 kHz wet stream and apply the same FIR as a
         * 2x interpolator. The factor of two restores unity pass-band gain. */
        filtered_wet_left = reverb_fir_push(
            spu->reverb_output_history_left, output_index, wet_left, 2u);
        filtered_wet_right = reverb_fir_push(
            spu->reverb_output_history_right, output_index, wet_right, 2u);
        spu->reverb_output_history_index = (uint8_t)(
            (output_index + 1u) % PSX_SPU_REVERB_FIR_TAPS);
    }

    mix_left += filtered_wet_left;
    mix_right += filtered_wet_right;
    if (filtered_wet_left != 0 || filtered_wet_right != 0)
        produced = true;

    (void)psx_spu_volume_sweep_tick(
        load_le16(&spu->registers[PSX_SPU_MASTER_VOLUME_LEFT_OFFSET]),
        &spu->master_volume_sweep_left);
    (void)psx_spu_volume_sweep_tick(
        load_le16(&spu->registers[PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET]),
        &spu->master_volume_sweep_right);
    mix_left = (mix_left * spu->master_volume_sweep_left.level) / 32768;
    mix_right = (mix_right * spu->master_volume_sweep_right.level) / 32768;
    *left = clamp_audio_sample(mix_left);
    *right = clamp_audio_sample(mix_right);
    return produced;
}


int16_t psx_spu_reverb_saturate(int32_t value)
{
    if (value > INT16_MAX) return INT16_MAX;
    if (value < INT16_MIN) return INT16_MIN;
    return (int16_t)value;
}

int32_t psx_spu_reverb_multiply_q15(int16_t lhs, int16_t rhs)
{
    const int32_t product = (int32_t)lhs * (int32_t)rhs;
    /* Keep the scaled product wide: comb-filter terms are accumulated
     * before the final 16-bit work-RAM saturation. */
    return product / 0x8000;
}

uint32_t psx_spu_reverb_resolve_address(const PsxSpu *spu,
                                        uint16_t relative_address)
{
    uint32_t base;
    uint32_t address;
    if (!spu || !spu->initialized)
        return 0u;
    base = ((uint32_t)load_le16(&spu->registers[
        PSX_SPU_REVERB_WORK_AREA_START_OFFSET]) *
        PSX_SPU_REVERB_ADDRESS_UNIT_BYTES) &
        PSX_SPU_REVERB_BUFFER_END_ADDRESS;
    address = (spu->reverb_buffer_address +
        (uint32_t)relative_address * PSX_SPU_REVERB_ADDRESS_UNIT_BYTES) &
        PSX_SPU_REVERB_BUFFER_END_ADDRESS;
    return address < base ? base : address;
}

void psx_spu_reverb_advance(PsxSpu *spu)
{
    uint32_t base;
    if (!spu || !spu->initialized)
        return;
    base = ((uint32_t)load_le16(&spu->registers[
        PSX_SPU_REVERB_WORK_AREA_START_OFFSET]) *
        PSX_SPU_REVERB_ADDRESS_UNIT_BYTES) &
        PSX_SPU_REVERB_BUFFER_END_ADDRESS;
    spu->reverb_buffer_address =
        (spu->reverb_buffer_address + 2u) &
        PSX_SPU_REVERB_BUFFER_END_ADDRESS;
    if (spu->reverb_buffer_address < base)
        spu->reverb_buffer_address = base;
}



static int32_t reverb_multiply_q15_wide(int32_t sample, int16_t volume)
{
    return (int32_t)(((int64_t)sample * (int64_t)volume) / 0x8000);
}

static uint32_t reverb_previous_sample_address(const PsxSpu *spu,
                                                uint16_t relative_address)
{
    const uint32_t base =
        ((uint32_t)load_le16(&spu->registers[
            PSX_SPU_REVERB_WORK_AREA_START_OFFSET]) *
         PSX_SPU_REVERB_ADDRESS_UNIT_BYTES) &
        PSX_SPU_REVERB_BUFFER_END_ADDRESS;
    const uint32_t address =
        psx_spu_reverb_resolve_address(spu, relative_address);
    return address >= base + 2u ? address - 2u : base;
}

static int16_t reverb_read_absolute(PsxSpu *spu, uint32_t address)
{
    spu_check_irq_address(spu, address);
    return (int16_t)load_le16(&spu->ram[address]);
}

static void reverb_write_absolute(PsxSpu *spu, uint32_t address,
                                  int32_t value)
{
    spu_check_irq_address(spu, address);
    store_le16(&spu->ram[address],
               (uint16_t)psx_spu_reverb_saturate(value));
}

static void reverb_process_reflection(PsxSpu *spu, int32_t input,
                                      uint16_t destination_offset,
                                      uint16_t delay_offset,
                                      int16_t wall_volume,
                                      int16_t iir_volume)
{
    const uint16_t destination_relative = load_le16(
        &spu->registers[destination_offset]);
    const uint16_t delay_relative = load_le16(
        &spu->registers[delay_offset]);
    const uint32_t destination = psx_spu_reverb_resolve_address(
        spu, destination_relative);
    const uint32_t previous_address = reverb_previous_sample_address(
        spu, destination_relative);
    const int32_t delayed = reverb_read_absolute(
        spu, psx_spu_reverb_resolve_address(spu, delay_relative));
    const int32_t previous = reverb_read_absolute(spu, previous_address);
    const int32_t wall = reverb_multiply_q15_wide(delayed, wall_volume);
    const int32_t reflected = reverb_multiply_q15_wide(
        input + wall - previous, iir_volume) + previous;

    reverb_write_absolute(spu, destination, reflected);
}

bool psx_spu_reverb_process_reflections(PsxSpu *spu, int16_t left_input,
                                       int16_t right_input)
{
    int16_t input_left_volume;
    int16_t input_right_volume;
    int16_t wall_volume;
    int16_t iir_volume;
    int32_t input_left;
    int32_t input_right;

    if (!spu || !spu->initialized)
        return false;

    input_left_volume = (int16_t)load_le16(&spu->registers[
        PSX_SPU_REVERB_CONFIG_VLIN_OFFSET]);
    input_right_volume = (int16_t)load_le16(&spu->registers[
        PSX_SPU_REVERB_CONFIG_VRIN_OFFSET]);
    wall_volume = (int16_t)load_le16(&spu->registers[
        PSX_SPU_REVERB_CONFIG_VWALL_OFFSET]);
    iir_volume = (int16_t)load_le16(&spu->registers[
        PSX_SPU_REVERB_CONFIG_VIIR_OFFSET]);

    input_left = psx_spu_reverb_multiply_q15(left_input,
                                              input_left_volume);
    input_right = psx_spu_reverb_multiply_q15(right_input,
                                               input_right_volume);

    /* The DIFF stage crosses channels: left reads dRDIFF and right dLDIFF. */
    reverb_process_reflection(spu, input_left,
        PSX_SPU_REVERB_CONFIG_MLSAME_OFFSET,
        PSX_SPU_REVERB_CONFIG_DLSAME_OFFSET, wall_volume, iir_volume);
    reverb_process_reflection(spu, input_right,
        PSX_SPU_REVERB_CONFIG_MRSAME_OFFSET,
        PSX_SPU_REVERB_CONFIG_DRSAME_OFFSET, wall_volume, iir_volume);
    reverb_process_reflection(spu, input_left,
        PSX_SPU_REVERB_CONFIG_MLDIFF_OFFSET,
        PSX_SPU_REVERB_CONFIG_DRDIFF_OFFSET, wall_volume, iir_volume);
    reverb_process_reflection(spu, input_right,
        PSX_SPU_REVERB_CONFIG_MRDIFF_OFFSET,
        PSX_SPU_REVERB_CONFIG_DLDIFF_OFFSET, wall_volume, iir_volume);
    return true;
}

static uint16_t reverb_displaced_address(uint16_t address,
                                            uint16_t displacement)
{
    return (uint16_t)(address - displacement);
}

static int32_t reverb_process_allpass(PsxSpu *spu, int32_t input,
                                      uint16_t memory_offset,
                                      uint16_t displacement,
                                      uint16_t volume_offset,
                                      bool write_enabled)
{
    const uint16_t memory_relative = load_le16(&spu->registers[memory_offset]);
    const uint16_t delay_relative = reverb_displaced_address(
        memory_relative, load_le16(&spu->registers[displacement]));
    const int32_t delayed = reverb_read_absolute(
        spu, psx_spu_reverb_resolve_address(spu, delay_relative));
    const int16_t volume = (int16_t)load_le16(&spu->registers[volume_offset]);
    const int32_t difference = input -
        reverb_multiply_q15_wide(delayed, volume);

    if (write_enabled)
        reverb_write_absolute(spu,
            psx_spu_reverb_resolve_address(spu, memory_relative), difference);
    return reverb_multiply_q15_wide(difference, volume) + delayed;
}

bool psx_spu_reverb_process(PsxSpu *spu, int16_t left_input,
                            int16_t right_input, int16_t *left_output,
                            int16_t *right_output)
{
    static const uint16_t left_comb_offsets[4] = {
        PSX_SPU_REVERB_CONFIG_MLCOMB1_OFFSET,
        PSX_SPU_REVERB_CONFIG_MLCOMB2_OFFSET,
        PSX_SPU_REVERB_CONFIG_MLCOMB3_OFFSET,
        PSX_SPU_REVERB_CONFIG_MLCOMB4_OFFSET
    };
    static const uint16_t right_comb_offsets[4] = {
        PSX_SPU_REVERB_CONFIG_MRCOMB1_OFFSET,
        PSX_SPU_REVERB_CONFIG_MRCOMB2_OFFSET,
        PSX_SPU_REVERB_CONFIG_MRCOMB3_OFFSET,
        PSX_SPU_REVERB_CONFIG_MRCOMB4_OFFSET
    };
    static const uint16_t comb_volume_offsets[4] = {
        PSX_SPU_REVERB_CONFIG_VCOMB1_OFFSET,
        PSX_SPU_REVERB_CONFIG_VCOMB2_OFFSET,
        PSX_SPU_REVERB_CONFIG_VCOMB3_OFFSET,
        PSX_SPU_REVERB_CONFIG_VCOMB4_OFFSET
    };
    int32_t comb_left = 0;
    int32_t comb_right = 0;
    int32_t output_left;
    int32_t output_right;

    if (!spu || !spu->initialized || !left_output || !right_output)
        return false;

    if ((spu->control & PSX_SPU_REVERB_MASTER_ENABLE) != 0u &&
        !psx_spu_reverb_process_reflections(spu, left_input, right_input))
        return false;

    for (unsigned i = 0u; i < 4u; ++i) {
        const int16_t left_sample = reverb_read_absolute(spu,
            psx_spu_reverb_resolve_address(spu,
                load_le16(&spu->registers[left_comb_offsets[i]])));
        const int16_t right_sample = reverb_read_absolute(spu,
            psx_spu_reverb_resolve_address(spu,
                load_le16(&spu->registers[right_comb_offsets[i]])));
        const int16_t volume = (int16_t)load_le16(
            &spu->registers[comb_volume_offsets[i]]);
        comb_left += psx_spu_reverb_multiply_q15(left_sample, volume);
        comb_right += psx_spu_reverb_multiply_q15(right_sample, volume);
    }

    output_left = reverb_process_allpass(spu, comb_left,
        PSX_SPU_REVERB_CONFIG_MLAPF1_OFFSET,
        PSX_SPU_REVERB_CONFIG_DAPF1_OFFSET,
        PSX_SPU_REVERB_CONFIG_VAPF1_OFFSET,
        (spu->control & PSX_SPU_REVERB_MASTER_ENABLE) != 0u);
    output_right = reverb_process_allpass(spu, comb_right,
        PSX_SPU_REVERB_CONFIG_MRAPF1_OFFSET,
        PSX_SPU_REVERB_CONFIG_DAPF1_OFFSET,
        PSX_SPU_REVERB_CONFIG_VAPF1_OFFSET,
        (spu->control & PSX_SPU_REVERB_MASTER_ENABLE) != 0u);
    output_left = reverb_process_allpass(spu, output_left,
        PSX_SPU_REVERB_CONFIG_MLAPF2_OFFSET,
        PSX_SPU_REVERB_CONFIG_DAPF2_OFFSET,
        PSX_SPU_REVERB_CONFIG_VAPF2_OFFSET,
        (spu->control & PSX_SPU_REVERB_MASTER_ENABLE) != 0u);
    output_right = reverb_process_allpass(spu, output_right,
        PSX_SPU_REVERB_CONFIG_MRAPF2_OFFSET,
        PSX_SPU_REVERB_CONFIG_DAPF2_OFFSET,
        PSX_SPU_REVERB_CONFIG_VAPF2_OFFSET,
        (spu->control & PSX_SPU_REVERB_MASTER_ENABLE) != 0u);

    *left_output = psx_spu_reverb_saturate(reverb_multiply_q15_wide(
        output_left, (int16_t)load_le16(&spu->registers[
            PSX_SPU_REVERB_OUTPUT_VOLUME_LEFT_OFFSET])));
    *right_output = psx_spu_reverb_saturate(reverb_multiply_q15_wide(
        output_right, (int16_t)load_le16(&spu->registers[
            PSX_SPU_REVERB_OUTPUT_VOLUME_RIGHT_OFFSET])));

    psx_spu_reverb_advance(spu);
    return true;
}

bool psx_spu_reverb_read16(PsxSpu *spu, uint16_t relative_address,
                           int16_t *value)
{
    uint32_t address;
    if (!spu || !spu->initialized || !value)
        return false;
    address = psx_spu_reverb_resolve_address(spu, relative_address);
    spu_check_irq_address(spu, address);
    *value = (int16_t)load_le16(&spu->ram[address]);
    return true;
}

bool psx_spu_reverb_write16(PsxSpu *spu, uint16_t relative_address,
                            int16_t value)
{
    uint32_t address;
    if (!spu || !spu->initialized)
        return false;
    address = psx_spu_reverb_resolve_address(spu, relative_address);
    spu_check_irq_address(spu, address);
    store_le16(&spu->ram[address], (uint16_t)value);
    return true;
}

bool psx_spu_mix_block(PsxSpu *spu, int16_t *interleaved_stereo,
                       size_t frame_capacity, size_t *frames_written)
{
    if (frames_written)
        *frames_written = 0u;
    if (!spu || !spu->initialized ||
        (!interleaved_stereo && frame_capacity != 0u) || !frames_written)
        return false;

    for (size_t frame = 0u; frame < frame_capacity; ++frame) {
        int16_t left = 0;
        int16_t right = 0;
        (void)psx_spu_mix_sample(spu, &left, &right);
        interleaved_stereo[frame * 2u] = left;
        interleaved_stereo[frame * 2u + 1u] = right;
    }
    *frames_written = frame_capacity;
    return true;
}

bool psx_spu_fifo_service_block(PsxSpu *spu, size_t *words_transferred)
{
    unsigned transfer_mode;
    if (words_transferred) *words_transferred = 0u;
    if (!spu || !spu->initialized || !words_transferred)
        return false;

    transfer_mode = (spu->control >> 4u) & 3u;
    if (transfer_mode == 2u) {
        /* The SPU transfer buffer holds 16 32-bit words (32 halfwords). */
        if (spu->fifo_count < PSX_SPU_FIFO_CAPACITY)
            return true;
    } else if (transfer_mode == 3u) {
        if (spu->fifo_count != 0u)
            return true;
    } else {
        return false;
    }

    if (!psx_spu_fifo_service(spu, PSX_SPU_FIFO_BLOCK_WORDS,
                              words_transferred))
        return false;
    return *words_transferred == PSX_SPU_FIFO_BLOCK_WORDS;
}

uint32_t psx_spu_active_voice_mask(const PsxSpu *spu)
{
    return (spu && spu->initialized) ? spu->active_voices : 0u;
}

bool psx_spu_read8(PsxSpu *spu, uint32_t address, uint8_t *value)
{
    uint16_t word;
    uint32_t aligned = address & ~1u;
    if (!value || aligned == PSX_SPU_BASE_ADDR +
        PSX_SPU_TRANSFER_DATA_OFFSET ||
        !psx_spu_read16(spu, aligned, &word)) return false;
    *value = (uint8_t)(word >> ((address & 1u) * 8u));
    return true;
}

bool psx_spu_write8(PsxSpu *spu, uint32_t address, uint8_t value)
{
    uint16_t word;
    const uint32_t aligned = address & ~1u;
    const unsigned shift = (address & 1u) * 8u;
    if (aligned == PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_DATA_OFFSET ||
        !psx_spu_read16(spu, aligned, &word)) return false;
    word = (uint16_t)((word & (uint16_t)~(0xffu << shift)) |
                      ((uint16_t)value << shift));
    return psx_spu_write16(spu, aligned, word);
}

/* ------------------------------------------------------------------------------------------------ */
/* Mixeur leger (mode allege, Dreamcast) : une voix a la fois sur un petit bloc, interpolation lineaire, enveloppe mise a jour par
 * bloc, pas de reverb. Les positions de lecture, les drapeaux de fin et l'enveloppe restent justes, meme quand rien n'est entendu. */

#define LITE_MAX 64u

/* Avance l'enveloppe de n echantillons. Retourne faux si la voix s'eteint. */
static bool lite_envelope(PsxSpu *spu, unsigned index, unsigned n)
{
    PsxSpuVoice *v = &spu->voices[index];
    const uint32_t sustain = ((v->adsr1 & 0x0fu) + 1u) << 11u;
    while (n != 0u) {
        unsigned shift, step_value, down, ticks;
        bool exponential, decreasing;
        int32_t step, next;
        if (v->envelope_phase == PSX_SPU_ADSR_ATTACK && v->envelope_level >= PSX_SPU_ENVELOPE_MAX) v->envelope_phase = PSX_SPU_ADSR_DECAY;
        if (v->envelope_phase == PSX_SPU_ADSR_DECAY && v->envelope_level <= sustain) v->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        if (v->envelope_phase == PSX_SPU_ADSR_OFF || (v->envelope_phase == PSX_SPU_ADSR_RELEASE && v->envelope_level == 0u)) {
            v->envelope_phase = PSX_SPU_ADSR_OFF;
            v->current_volume = 0u;
            spu->active_voices &= ~(1u << index);
            return false;
        }
        adsr_rate_parameters(v, v->envelope_phase, &shift, &step_value, &exponential, &decreasing);
        if ((step_value | (shift << 2u)) == 0x7fu || (decreasing ? v->envelope_level == 0u : v->envelope_level >= PSX_SPU_ENVELOPE_MAX)) break;
        step = (int32_t)(7u - step_value);
        if (decreasing) step = ~step;
        step *= (int32_t)(1u << ((shift < 11u) ? (11u - shift) : 0u));
        down = shift > 11u ? shift - 11u : 0u;                          /* compteur : + (0x8000 >> down) par echantillon */
        if (exponential && !decreasing && v->envelope_level > 0x6000u) {
            if (shift < 10u) step >>= 2; else if (shift >= 11u) down += 2u; else { step >>= 1; down += 1u; }
        } else if (exponential && decreasing) step = (step * (int32_t)v->envelope_level) >> 15;
        if (down > 15u) down = 15u;
        v->envelope_counter &= 0x7fffu;
        ticks = (0x8000u - v->envelope_counter + (0x8000u >> down) - 1u) >> (15u - down);
        if (ticks > n) { v->envelope_counter = (uint16_t)(v->envelope_counter + (n << (15u - down))); break; }
        n -= ticks;
        v->envelope_counter = 0u;
        next = (int32_t)v->envelope_level + step;
        if (next > (int32_t)PSX_SPU_ENVELOPE_MAX) next = (int32_t)PSX_SPU_ENVELOPE_MAX;
        if (next < 0) next = 0;
        if (v->envelope_phase == PSX_SPU_ADSR_DECAY && next < (int32_t)sustain) next = (int32_t)sustain;
        v->envelope_level = (uint16_t)next;
    }
    v->current_volume = v->envelope_level;
    return true;
}

/* Bloc ADPCM suivant. decode = faux : on ne lit que les drapeaux (voix inaudible). Retourne faux si la voix est finie. */
static bool lite_next_block(PsxSpu *spu, unsigned index, bool decode)
{
    PsxSpuVoice *v = &spu->voices[index];
    uint32_t at;
    const uint8_t *block;
    if (v->block_valid && (v->block_flags & 0x01u) != 0u) {             /* fin du bloc precedent marque "fin" */
        v->block_valid = false;
        if ((v->block_flags & 0x04u) == 0u) { spu->active_voices &= ~(1u << index); return false; }
        v->playback_address = ((uint32_t)v->repeat_address * 8u) & (PSX_SPU_RAM_BYTES - 1u);
    }
    at = v->playback_address & (PSX_SPU_RAM_BYTES - 1u) & ~15u;
    block = &spu->ram[at];
    if ((spu->control & PSX_SPU_IRQ_ENABLE) != 0u) for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; ++i) spu_check_irq_address(spu, at + i);
    if (decode) {
        if (!psx_spu_adpcm_decode_block(&v->adpcm_state, block, v->decoded_samples, &v->block_flags)) {
            spu->active_voices &= ~(1u << index); v->block_valid = false; return false;
        }
    } else {
        v->block_flags = block[1];
        memset(v->decoded_samples, 0, sizeof v->decoded_samples);
    }
    if ((v->block_flags & 0x02u) != 0u) {
        v->repeat_address = (uint16_t)(at / 8u);
        store_le16(&spu->registers[index * PSX_SPU_VOICE_REGISTER_BYTES + 0x0eu], v->repeat_address);
    }
    v->playback_address = (at + PSX_SPU_ADPCM_BLOCK_BYTES) & (PSX_SPU_RAM_BYTES - 1u);
    v->sample_index = 0u;
    v->block_valid = true;
    return true;
}

static int32_t lite_volume(uint16_t control, PsxSpuVolumeSweep *sweep, unsigned n)
{
    if ((control & 0x8000u) == 0u) { sweep->level = (int16_t)(control << 1u); sweep->counter = 0u; }
    else while (n--) (void)psx_spu_volume_sweep_tick(control, sweep);
    return sweep->level;
}

void psx_spu_mix_lite(PsxSpu *spu, const int16_t *cd, int16_t *out, unsigned frames, bool muted)
{
    int32_t left[LITE_MAX], right[LITE_MAX];
    int16_t noise[LITE_MAX];
    uint32_t noise_mask;
    if (!spu || !spu->initialized || !out || frames == 0u || frames > LITE_MAX) return;
    memset(left, 0, sizeof(left[0]) * frames);
    memset(right, 0, sizeof(right[0]) * frames);
    noise_mask = (load_le16(&spu->registers[PSX_SPU_NOISE_ENABLE_LOW_OFFSET]) |
                  ((uint32_t)load_le16(&spu->registers[PSX_SPU_NOISE_ENABLE_HIGH_OFFSET]) << 16u)) & spu->active_voices;
    if (noise_mask != 0u) for (unsigned f = 0u; f < frames; ++f) (void)psx_spu_noise_tick(spu, &noise[f]);

    for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i) {
        PsxSpuVoice *v = &spu->voices[i];
        const int32_t vol_l = lite_volume(v->volume_left, &v->volume_sweep_left, frames);
        const int32_t vol_r = lite_volume(v->volume_right, &v->volume_sweep_right, frames);
        const uint32_t step = v->pitch > 0x3fffu ? 0x4000u : v->pitch;
        uint32_t phase = v->pitch_phase;
        int32_t gl, gr;
        if ((spu->active_voices & (1u << i)) == 0u || !lite_envelope(spu, i, frames)) continue;
        gl = (vol_l * (int32_t)v->envelope_level) >> 15;
        gr = (vol_r * (int32_t)v->envelope_level) >> 15;
        if (muted || (gl == 0 && gr == 0) || (noise_mask & (1u << i)) != 0u) {
            uint32_t skip;
            phase += step * frames;
            skip = phase >> 12u;
            v->pitch_phase = (uint16_t)(phase & 0xfffu);
            while (skip != 0u) {
                uint32_t k;
                if ((!v->block_valid || v->sample_index >= PSX_SPU_ADPCM_BLOCK_SAMPLES) && !lite_next_block(spu, i, false)) break;
                k = PSX_SPU_ADPCM_BLOCK_SAMPLES - v->sample_index;
                if (k > skip) k = skip;
                v->sample_index = (uint8_t)(v->sample_index + k);
                skip -= k;
            }
            if (!muted && (noise_mask & (1u << i)) != 0u)
                for (unsigned f = 0u; f < frames; ++f) { left[f] += (noise[f] * gl) >> 15; right[f] += (noise[f] * gr) >> 15; }
            continue;
        }
        {
            int32_t s0 = v->sample_history[2], s1 = v->sample_history[3];
            unsigned at = v->block_valid ? v->sample_index : PSX_SPU_ADPCM_BLOCK_SAMPLES;
            for (unsigned f = 0u; f < frames; ++f) {
                const int32_t s = s0 + (((s1 - s0) * (int32_t)phase) >> 12);
                left[f] += (s * gl) >> 15;
                right[f] += (s * gr) >> 15;
                phase += step;
                while (phase >= 0x1000u) {
                    phase -= 0x1000u;
                    if (at >= PSX_SPU_ADPCM_BLOCK_SAMPLES) {
                        if (!lite_next_block(spu, i, true)) goto voice_done;
                        at = 0u;
                    }
                    s0 = s1; s1 = v->decoded_samples[at++];
                }
            }
voice_done:
            v->sample_index = (uint8_t)at;
            v->sample_history[2] = (int16_t)s0; v->sample_history[3] = (int16_t)s1;
            v->current_sample_valid = true;
            v->pitch_phase = (uint16_t)(phase & 0xfffu);
        }
    }

    {
        const int32_t ml = lite_volume(load_le16(&spu->registers[PSX_SPU_MASTER_VOLUME_LEFT_OFFSET]), &spu->master_volume_sweep_left, frames);
        const int32_t mr = lite_volume(load_le16(&spu->registers[PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET]), &spu->master_volume_sweep_right, frames);
        const bool use_cd = cd && (spu->control & PSX_SPU_CD_AUDIO_ENABLE) != 0u;
        const int32_t cl = (int16_t)load_le16(&spu->registers[PSX_SPU_CD_VOLUME_LEFT_OFFSET]);
        const int32_t cr = (int16_t)load_le16(&spu->registers[PSX_SPU_CD_VOLUME_RIGHT_OFFSET]);
        if (muted) return;
        for (unsigned f = 0u; f < frames; ++f) {
            int32_t l = left[f], r = right[f];
            if (use_cd) { l += (cd[f * 2u] * cl) >> 15; r += (cd[f * 2u + 1u] * cr) >> 15; }
            /* borne avant le volume general : evite tout depassement 32 bits */
            l = l > 65535 ? 65535 : l < -65535 ? -65535 : l; r = r > 65535 ? 65535 : r < -65535 ? -65535 : r;
            l = (l * (ml >> 1)) >> 14; r = (r * (mr >> 1)) >> 14;
            out[f * 2u] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            out[f * 2u + 1u] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
        }
    }
}
