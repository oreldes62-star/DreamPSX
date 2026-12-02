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
            store_le16(&spu->ram[ram_address], value);
        } else {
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
        for (unsigned i = 0u; i < PSX_SPU_ADPCM_BLOCK_BYTES; ++i)
            block[i] = spu->ram[(block_address + i) &
                                (PSX_SPU_RAM_BYTES - 1u)];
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
        voice->current_sample_valid = true;
        *sample = voice->current_sample;
        return true;
    }

    phase = (uint32_t)voice->pitch_phase +
            psx_spu_voice_effective_pitch(spu, voice_index);
    while (phase >= 0x1000u) {
        phase -= 0x1000u;
        if (!psx_spu_voice_next_sample(spu, voice_index,
                                       &voice->current_sample)) {
            voice->current_sample_valid = false;
            return false;
        }
    }
    voice->pitch_phase = (uint16_t)phase;
    *sample = voice->current_sample;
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
    int64_t accumulator = 0;
    uint8_t read_index = write_index;

    history[write_index] = sample;
    for (unsigned tap = 0u; tap < PSX_SPU_REVERB_FIR_TAPS; ++tap) {
        accumulator += (int64_t)history[read_index] *
                       reverb_fir_coefficients[tap];
        read_index = (uint8_t)(read_index == 0u ?
            PSX_SPU_REVERB_FIR_TAPS - 1u : read_index - 1u);
    }
    accumulator = (accumulator * (int64_t)gain) / 0x8000;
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
    for (unsigned i = 0u; i < PSX_SPU_VOICE_COUNT; ++i) {
        PsxSpuVoice *voice = &spu->voices[i];
        int16_t sample;
        uint16_t envelope;
        int32_t volume_left;
        int32_t volume_right;
        int64_t enveloped;

        voice->output_sample = 0;
        (void)psx_spu_volume_sweep_tick(voice->volume_left,
                                        &voice->volume_sweep_left);
        (void)psx_spu_volume_sweep_tick(voice->volume_right,
                                        &voice->volume_sweep_right);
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
        enveloped = ((int64_t)sample * envelope) / PSX_SPU_ENVELOPE_MAX;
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

static int16_t reverb_read_absolute(const PsxSpu *spu, uint32_t address)
{
    return (int16_t)load_le16(&spu->ram[address]);
}

static void reverb_write_absolute(PsxSpu *spu, uint32_t address,
                                  int32_t value)
{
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

bool psx_spu_reverb_read16(const PsxSpu *spu, uint16_t relative_address,
                           int16_t *value)
{
    uint32_t address;
    if (!spu || !spu->initialized || !value)
        return false;
    address = psx_spu_reverb_resolve_address(spu, relative_address);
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
