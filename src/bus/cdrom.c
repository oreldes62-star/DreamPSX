#include "dreampsx/cdrom.h"
#include <string.h>

static void clear_sector_info(PsxCdrom *cdrom)
{
    cdrom->sector_info_valid = false;
    cdrom->current_disc_lba = 0u;
    cdrom->current_disc_lba_valid = false;
    memset(cdrom->sector_header, 0, sizeof(cdrom->sector_header));
    memset(cdrom->sector_subheader, 0, sizeof(cdrom->sector_subheader));
}

static bool encode_msf_bcd(size_t frames, uint8_t output[3])
{
    size_t minute = frames / (60u * 75u);
    size_t second = (frames / 75u) % 60u;
    size_t frame = frames % 75u;
    if (!output || minute > 99u) return false;
    output[0] = (uint8_t)(((minute / 10u) << 4u) | (minute % 10u));
    output[1] = (uint8_t)(((second / 10u) << 4u) | (second % 10u));
    output[2] = (uint8_t)(((frame / 10u) << 4u) | (frame % 10u));
    return true;
}

static uint8_t cdrom_status(const PsxCdrom *cdrom)
{
    uint8_t status = (uint8_t)(cdrom->index & 3u);
    if (cdrom->parameter_count == 0u) status |= 1u << 3u;
    if (cdrom->parameter_count < PSX_CDROM_FIFO_CAPACITY)
        status |= 1u << 4u;
    if (cdrom->response_count != 0u) status |= 1u << 5u;
    if ((cdrom->request & 0x80u) != 0u && cdrom->data_count != 0u)
        status |= 1u << 6u;
    if ((cdrom->drive_status & 0x20u) != 0u) status |= 1u << 7u;
    return status;
}

static bool push_response(PsxCdrom *cdrom, uint8_t value)
{
    uint8_t tail;
    if (cdrom->response_count >= PSX_CDROM_FIFO_CAPACITY) return false;
    tail = (uint8_t)((cdrom->response_head + cdrom->response_count) %
                     PSX_CDROM_FIFO_CAPACITY);
    cdrom->responses[tail] = value;
    ++cdrom->response_count;
    return true;
}

static bool pop_parameter(PsxCdrom *cdrom, uint8_t *value)
{
    if (cdrom->parameter_count == 0u) return false;
    *value = cdrom->parameters[cdrom->parameter_head];
    cdrom->parameter_head = (uint8_t)((cdrom->parameter_head + 1u) %
                                      PSX_CDROM_FIFO_CAPACITY);
    --cdrom->parameter_count;
    return true;
}

static void command_complete(PsxCdrom *cdrom, uint8_t interrupt)
{
    if (interrupt >= 1u && interrupt <= 5u)
        cdrom->interrupt_flags |= (uint8_t)(1u << (interrupt - 1u));
}

/* En interne les interruptions sont un masque de bits (INT n -> bit n-1) ; le registre materiel, lui, contient le
 * NUMERO de l'interruption en cours (INT3 se lit 3). On convertit aux bornes. */
static uint8_t cd_irq_number(uint8_t mask)
{
    for (uint8_t n = 1u; n <= 5u; ++n)
        if ((mask & (1u << (n - 1u))) != 0u) return n;
    return 0u;
}

static bool bcd_valid(uint8_t value, unsigned maximum)
{
    const unsigned high = (unsigned)(value >> 4u);
    const unsigned low = (unsigned)(value & 0x0fu);
    return high <= 9u && low <= 9u && high * 10u + low <= maximum;
}

static void command_error(PsxCdrom *cdrom)
{
    /* le bit d'erreur accompagne cette reponse ; sur la console il ne reste pas colle a l'etat du lecteur ensuite */
    if (cdrom->command_latency_cycles == 0u) cdrom->drive_status |= 0x01u;
    (void)push_response(cdrom, (uint8_t)(cdrom->drive_status | 0x01u));
    command_complete(cdrom, 5u);
}


static void reset_xa_audio(PsxCdrom *cdrom)
{
    psx_xa_adpcm_reset(&cdrom->xa_decoder_state[0]);
    psx_xa_adpcm_reset(&cdrom->xa_decoder_state[1]);
    cdrom->xa_decoder_format_valid = false;
    cdrom->xa_decoder_file = 0u;
    cdrom->xa_decoder_channel = 0u;
    memset(&cdrom->xa_decoder_format, 0, sizeof(cdrom->xa_decoder_format));
    cdrom->xa_pcm_head = 0u;
    cdrom->xa_pcm_count = 0u;
    cdrom->xa_pcm_segment_head = 0u;
    cdrom->xa_pcm_segment_count = 0u;
    memset(cdrom->xa_pcm_segments, 0, sizeof(cdrom->xa_pcm_segments));
    cdrom->xa_pcm_sample_rate = 0u;
    cdrom->xa_dropped_sectors = 0u;
    cdrom->xa_audio_clock_phase = 0u;
    cdrom->xa_audio_clock_rate_hz = 0u;
    cdrom->xa_audio_due_frames = 0u;
    cdrom->xa_audio_underrun_frames = 0u;

}

static PsxCdromXaPcmSegment *xa_pcm_segment_at(PsxCdrom *cdrom,
                                                       uint8_t offset)
{
    uint8_t index = (uint8_t)((cdrom->xa_pcm_segment_head + offset) %
                              PSX_CDROM_XA_PCM_SEGMENTS);
    return &cdrom->xa_pcm_segments[index];
}

static bool xa_pcm_can_append_segment(const PsxCdrom *cdrom,
                                      uint16_t sample_rate_hz)
{
    uint8_t tail;
    if (cdrom->xa_pcm_segment_count == 0u) return true;
    tail = (uint8_t)((cdrom->xa_pcm_segment_head +
                      cdrom->xa_pcm_segment_count - 1u) %
                     PSX_CDROM_XA_PCM_SEGMENTS);
    return cdrom->xa_pcm_segments[tail].sample_rate_hz == sample_rate_hz ||
           cdrom->xa_pcm_segment_count < PSX_CDROM_XA_PCM_SEGMENTS;
}

static void xa_pcm_append_segment(PsxCdrom *cdrom, uint32_t frames,
                                  uint16_t sample_rate_hz)
{
    uint8_t tail;
    if (cdrom->xa_pcm_segment_count != 0u) {
        tail = (uint8_t)((cdrom->xa_pcm_segment_head +
                          cdrom->xa_pcm_segment_count - 1u) %
                         PSX_CDROM_XA_PCM_SEGMENTS);
        if (cdrom->xa_pcm_segments[tail].sample_rate_hz == sample_rate_hz) {
            cdrom->xa_pcm_segments[tail].frames += frames;
            return;
        }
    }
    tail = (uint8_t)((cdrom->xa_pcm_segment_head +
                      cdrom->xa_pcm_segment_count) %
                     PSX_CDROM_XA_PCM_SEGMENTS);
    cdrom->xa_pcm_segments[tail].frames = frames;
    cdrom->xa_pcm_segments[tail].sample_rate_hz = sample_rate_hz;
    ++cdrom->xa_pcm_segment_count;
}

static uint16_t xa_pcm_rate_at_offset(const PsxCdrom *cdrom,
                                      uint32_t frame_offset)
{
    for (uint8_t i = 0u; i < cdrom->xa_pcm_segment_count; ++i) {
        uint8_t index = (uint8_t)((cdrom->xa_pcm_segment_head + i) %
                                  PSX_CDROM_XA_PCM_SEGMENTS);
        const PsxCdromXaPcmSegment *segment = &cdrom->xa_pcm_segments[index];
        if (frame_offset < segment->frames)
            return segment->sample_rate_hz;
        frame_offset -= segment->frames;
    }
    return cdrom->xa_pcm_segment_count != 0u
        ? cdrom->xa_pcm_segments[(cdrom->xa_pcm_segment_head +
            cdrom->xa_pcm_segment_count - 1u) % PSX_CDROM_XA_PCM_SEGMENTS]
              .sample_rate_hz
        : 0u;
}

/* Returns true when the sector is consumed by XA, including a bounded-queue drop. */
static bool queue_xa_sector(PsxCdrom *cdrom, const uint8_t *data, size_t size)
{
    PsxDiscXaAudioFormat format;
    PsxXaAdpcmState next_state[2];
    bool format_changed;
    size_t frames = 0u;
    size_t tail;

    if (!psx_cdrom_get_xa_audio_format(cdrom, &format)) return false;
    if (cdrom->xa_pcm_count >= PSX_CDROM_XA_PCM_QUEUE_FRAMES) {
        ++cdrom->xa_dropped_sectors;
        /* A skipped sector breaks ADPCM predictor continuity. */
        cdrom->xa_decoder_format_valid = false;
        return true;
    }

    if (format.bits_per_sample == 4u)
        frames = format.channels == 1u ? 4032u : 2016u;
    else if (format.bits_per_sample == 8u)
        frames = format.channels == 1u ? 2016u : 1008u;

    if (frames > PSX_CDROM_XA_PCM_QUEUE_FRAMES - cdrom->xa_pcm_count ||
        !xa_pcm_can_append_segment(cdrom, format.sample_rate_hz)) {
        ++cdrom->xa_dropped_sectors;
        /* Resume with fresh predictors after this discontinuity. */
        cdrom->xa_decoder_format_valid = false;
        return true;
    }

    format_changed = !cdrom->xa_decoder_format_valid ||
        cdrom->xa_decoder_format.sample_rate_hz != format.sample_rate_hz ||
        cdrom->xa_decoder_format.channels != format.channels ||
        cdrom->xa_decoder_format.bits_per_sample != format.bits_per_sample ||
        cdrom->xa_decoder_format.emphasis != format.emphasis ||
        cdrom->xa_decoder_file != cdrom->xa_subheader.file ||
        cdrom->xa_decoder_channel != cdrom->xa_subheader.channel;

    tail = ((size_t)cdrom->xa_pcm_head + cdrom->xa_pcm_count) %
           PSX_CDROM_XA_PCM_QUEUE_FRAMES;
    if (format_changed) {
        psx_xa_adpcm_reset(&next_state[0]);
        psx_xa_adpcm_reset(&next_state[1]);
    } else {
        next_state[0] = cdrom->xa_decoder_state[0];
        next_state[1] = cdrom->xa_decoder_state[1];
    }
    if (!psx_xa_adpcm_decode_sector(
            data, size, &format, next_state,
            cdrom->xa_pcm_left + tail, cdrom->xa_pcm_right + tail,
            PSX_CDROM_XA_PCM_STORAGE_FRAMES - tail, &frames)) {
        /* A malformed XA sector is also a stream discontinuity. Consume it
           as a dropped audio sector and restart predictors on the next one. */
        ++cdrom->xa_dropped_sectors;
        cdrom->xa_decoder_format_valid = false;
        return true;
    }

    /* The storage arrays include one sector of mirrored tail room, allowing
       a contiguous decode even when the ring write wraps around. */
    if (tail + frames > PSX_CDROM_XA_PCM_QUEUE_FRAMES) {
        size_t wrapped = tail + frames - PSX_CDROM_XA_PCM_QUEUE_FRAMES;
        memcpy(cdrom->xa_pcm_left,
               cdrom->xa_pcm_left + PSX_CDROM_XA_PCM_QUEUE_FRAMES,
               wrapped * sizeof(cdrom->xa_pcm_left[0]));
        memcpy(cdrom->xa_pcm_right,
               cdrom->xa_pcm_right + PSX_CDROM_XA_PCM_QUEUE_FRAMES,
               wrapped * sizeof(cdrom->xa_pcm_right[0]));
    }

    if (cdrom->xa_pcm_count == 0u) {
        cdrom->xa_pcm_sample_rate = format.sample_rate_hz;
        cdrom->xa_audio_clock_rate_hz = format.sample_rate_hz;
        cdrom->xa_audio_clock_phase = 0u;
    }
    xa_pcm_append_segment(cdrom, (uint32_t)frames, format.sample_rate_hz);
    cdrom->xa_decoder_state[0] = next_state[0];
    cdrom->xa_decoder_state[1] = next_state[1];
    cdrom->xa_decoder_format = format;
    cdrom->xa_decoder_file = cdrom->xa_subheader.file;
    cdrom->xa_decoder_channel = cdrom->xa_subheader.channel;
    cdrom->xa_decoder_format_valid = true;
    cdrom->xa_pcm_count = (uint16_t)(cdrom->xa_pcm_count + frames);
    return true;
}

static bool load_current_sector(PsxCdrom *cdrom)
{
    const unsigned minute = (unsigned)(cdrom->location[0] >> 4u) * 10u +
                            (unsigned)(cdrom->location[0] & 0x0fu);
    const unsigned second = (unsigned)(cdrom->location[1] >> 4u) * 10u +
                            (unsigned)(cdrom->location[1] & 0x0fu);
    const unsigned frame = (unsigned)(cdrom->location[2] >> 4u) * 10u +
                           (unsigned)(cdrom->location[2] & 0x0fu);
    const unsigned absolute_frame = minute * 60u * 75u +
                                    second * 75u + frame;
    size_t offset;
    if ((!cdrom->iso_data && !cdrom->disc.mounted) || !bcd_valid(cdrom->location[0], 99u) ||
        !bcd_valid(cdrom->location[1], 59u) ||
        !bcd_valid(cdrom->location[2], 74u) || absolute_frame < 150u)
        return false;
    offset = (size_t)(absolute_frame - 150u);
    cdrom->xa_subheader_valid = false;
    cdrom->cdda_pcm_index = 0u;
    cdrom->seek_position_valid = false;
    clear_sector_info(cdrom);
    if (cdrom->disc.mounted) {
        PsxDiscTrackMode track_mode;
        /* les pistes muettes ajoutees apres la fin ne servent qu'a la musique : pour une lecture de donnees, il n'y a rien */
        if (!psx_disc_get_track_mode(&cdrom->disc, offset, &track_mode) ||
            (cdrom->disc.stripped && !cdrom->cdda_play_active && offset >= cdrom->disc.sector_count)) {
            if (!cdrom->disc.stripped || cdrom->cdda_play_active) return false;
            /* fichier retire d'un disque allege : la lecture avance dans le vide au lieu d'echouer sans fin */
            memset(cdrom->sector_data, 0, PSX_CDROM_SECTOR_SIZE);
            cdrom->data_count = PSX_CDROM_SECTOR_SIZE;
            cdrom->seek_frame = absolute_frame;
            cdrom->seek_position_valid = true;
            goto sector_loaded;
        }
        if (cdrom->cdda_play_active &&
            track_mode != PSX_DISC_AUDIO_2352)
            return false;
        if (track_mode == PSX_DISC_AUDIO_2352) {
            uint8_t raw_audio[2352u];
            if (cdrom->cdda_play_active && cdrom->cdda_skip_read) memset(raw_audio, 0, sizeof raw_audio);
            else if (!cdrom->cdda_play_active ||
                !psx_disc_read_audio_sector(&cdrom->disc, offset, raw_audio))
                return false;
            for (size_t i = 0u; i < PSX_CDROM_CDDA_SECTOR_FRAMES; ++i) {
                const size_t byte = i * 4u;
                cdrom->cdda_pcm_left[i] = (int16_t)(
                    (uint16_t)raw_audio[byte] |
                    ((uint16_t)raw_audio[byte + 1u] << 8u));
                cdrom->cdda_pcm_right[i] = (int16_t)(
                    (uint16_t)raw_audio[byte + 2u] |
                    ((uint16_t)raw_audio[byte + 3u] << 8u));
            }
            cdrom->data_count = 0u;
            cdrom->current_disc_lba = offset;
            cdrom->current_disc_lba_valid = true;
            cdrom->sector_info_valid = true;
            cdrom->drive_status &= (uint8_t)~0x01u;
            cdrom->drive_status |= 0x22u;
            command_complete(cdrom, 1u);
            return true;
        }
        /* Secteur audio XA (son des videos, musiques) : il part au decodeur sans toucher au dernier secteur de donnees recu et
         * sans interrompre le programme, sinon celui-ci attendrait des donnees qui n'existent pas. */
        if (cdrom->command_latency_cycles != 0u && track_mode == PSX_DISC_MODE2_2352 && (cdrom->mode & 0x48u) != 0u) {
            static uint8_t xa[PSX_DISC_SECTOR_FORM2_DATA_SIZE];
            PsxDiscXaSubheader sub;
            if (psx_disc_read_sector_form2_ex(&cdrom->disc, offset, xa, &sub) && (sub.submode & 0x44u) == 0x44u) {
                cdrom->xa_subheader = sub;
                cdrom->xa_subheader_valid = true;
                if ((cdrom->mode & 0x08u) != 0u && !psx_cdrom_xa_sector_matches_filter(cdrom)) {
                    if ((cdrom->mode & 0x40u) == 0u) cdrom->xa_decoder_format_valid = false;
                    goto xa_done;
                }
                if ((cdrom->mode & 0x40u) != 0u) { (void)queue_xa_sector(cdrom, xa, sizeof xa); goto xa_done; }
                cdrom->xa_subheader_valid = false;
            }
        }
        if ((cdrom->mode & 0x20u) != 0u && !cdrom->cdda_play_active &&
            (track_mode == PSX_DISC_MODE2_2352 || track_mode == PSX_DISC_MODE1_2352)) {
            /* Mode 0x20 : le secteur entier (2340 octets, apres la synchro) : en-tete, sous-en-tete, donnees... */
            uint8_t raw[2352u];
            if (psx_disc_read_raw_sector(&cdrom->disc, offset, raw)) {
                memcpy(cdrom->sector_data, raw + 12u, 2340u);
                cdrom->data_count = 2340u;
                cdrom->xa_subheader_valid = false;
                cdrom->current_disc_lba = offset;
                cdrom->current_disc_lba_valid = true;
                goto sector_loaded;
            }
        }
        if (track_mode == PSX_DISC_MODE2_2352 &&
            psx_disc_read_sector_form2_ex(&cdrom->disc, offset,
                                          cdrom->sector_data,
                                          &cdrom->xa_subheader)) {
            cdrom->data_count = PSX_DISC_SECTOR_FORM2_DATA_SIZE;
            cdrom->xa_subheader_valid = true;
        } else {
            if (!psx_disc_read_sector(&cdrom->disc, offset,
                                      cdrom->sector_data))
                return false;
            cdrom->data_count = PSX_CDROM_SECTOR_SIZE;
        }
        cdrom->current_disc_lba = offset;
        cdrom->current_disc_lba_valid = true;
    } else {
        offset *= PSX_CDROM_SECTOR_SIZE;
        if (offset > cdrom->iso_size ||
            cdrom->iso_size - offset < PSX_CDROM_SECTOR_SIZE)
            return false;
        memcpy(cdrom->sector_data, cdrom->iso_data + offset,
               PSX_CDROM_SECTOR_SIZE);
        cdrom->data_count = PSX_CDROM_SECTOR_SIZE;
    }
sector_loaded:
    if (false) {
xa_done:
        cdrom->current_disc_lba = offset;
        cdrom->current_disc_lba_valid = true;
        cdrom->sector_info_valid = true;
        cdrom->drive_status &= (uint8_t)~0x01u;
        cdrom->drive_status |= 0x22u;
        return true;
    }
    cdrom->sector_info_valid = true;
    cdrom->data_index = 0u;

    /* XA audio+realtime sectors bypass the CPU FIFO when enabled. */
    if (cdrom->xa_subheader_valid &&
        (cdrom->xa_subheader.submode & 0x44u) == 0x44u) {
        bool filter_enabled = (cdrom->mode & 0x08u) != 0u;
        bool filter_match = psx_cdrom_xa_sector_matches_filter(cdrom);
        if (filter_enabled && !filter_match) {
            /* A filtered-out XA sector is a gap in the selected stream.
               Do not carry ADPCM predictors across it. */
            cdrom->xa_decoder_format_valid = false;
            cdrom->data_count = 0u;
        } else if ((cdrom->mode & 0x40u) != 0u) {
            if (queue_xa_sector(cdrom, cdrom->sector_data, cdrom->data_count)) cdrom->data_count = 0u;
        } else if (filter_enabled) {
            cdrom->data_count = 0u;
        }
    }

    cdrom->drive_status &= (uint8_t)~0x01u;
    cdrom->drive_status |= 0x22u;
    if (cdrom->command_latency_cycles != 0u) { cdrom->int1_due = true; cdrom->int1_delay = 30000u; return true; }
    command_complete(cdrom, 1u);
    return true;
}

static void increment_location(PsxCdrom *cdrom)
{
    unsigned minute = (unsigned)(cdrom->location[0] >> 4u) * 10u +
                      (unsigned)(cdrom->location[0] & 0x0fu);
    unsigned second = (unsigned)(cdrom->location[1] >> 4u) * 10u +
                      (unsigned)(cdrom->location[1] & 0x0fu);
    unsigned frame = (unsigned)(cdrom->location[2] >> 4u) * 10u +
                     (unsigned)(cdrom->location[2] & 0x0fu);
    if (++frame >= 75u) {
        frame = 0u;
        if (++second >= 60u) {
            second = 0u;
            if (minute < 99u) ++minute;
        }
    }
    cdrom->location[0] = (uint8_t)(((minute / 10u) << 4u) | (minute % 10u));
    cdrom->location[1] = (uint8_t)(((second / 10u) << 4u) | (second % 10u));
    cdrom->location[2] = (uint8_t)(((frame / 10u) << 4u) | (frame % 10u));
}

static void execute_command_inner(PsxCdrom *cdrom, uint8_t command);
static void execute_command(PsxCdrom *cdrom, uint8_t command)
{
    execute_command_inner(cdrom, command);
    if (cdrom->command_latency_cycles != 0u) { /* la file de parametres est videe apres chaque commande */
        cdrom->parameter_count = 0u;
        cdrom->parameter_head = 0u;
    }
}

static void execute_command_inner(PsxCdrom *cdrom, uint8_t command)
{
    switch (command) {
    case 0x01u: /* Getstat */
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x03u: /* Play: begin CDDA playback at the selected track. */
        {
            uint8_t track_number = 0u;
            size_t track_lba;
            PsxDiscTrackMode track_mode;
            if (cdrom->parameter_count > 1u) {
                command_error(cdrom);
                break;
            }
            if (cdrom->parameter_count != 0u) {
                if (!pop_parameter(cdrom, &track_number) ||
                    !bcd_valid(track_number, 99u)) {
                    command_error(cdrom);
                    break;
                }
                track_number = (uint8_t)((track_number >> 4u) * 10u +
                                         (track_number & 0x0fu));
            }
            if (!cdrom->disc.mounted) {
                command_error(cdrom);
                break;
            }
            if (track_number == 0u && cdrom->cdda_paused) {
                /* Resume the buffered sector at its exact PCM frame cursor. */
                cdrom->cdda_paused = false;
                cdrom->cdda_play_active = true;
                cdrom->read_active = true;
                cdrom->drive_status &= (uint8_t)~0x02u;
                cdrom->drive_status |= 0x22u;
                (void)push_response(cdrom, cdrom->drive_status);
                command_complete(cdrom, 3u);
                break;
            }
            if (track_number != 0u) {
                if (!psx_disc_get_track_start_lba(&cdrom->disc,
                                                  track_number, &track_lba) ||
                    !psx_disc_get_track_mode(&cdrom->disc, track_lba,
                                             &track_mode) ||
                    track_mode != PSX_DISC_AUDIO_2352 ||
                    !encode_msf_bcd(track_lba + 150u, cdrom->location)) {
                    command_error(cdrom);
                    break;
                }
            } else {
                const unsigned minute =
                    (unsigned)(cdrom->location[0] >> 4u) * 10u +
                    (unsigned)(cdrom->location[0] & 0x0fu);
                const unsigned second =
                    (unsigned)(cdrom->location[1] >> 4u) * 10u +
                    (unsigned)(cdrom->location[1] & 0x0fu);
                const unsigned frame =
                    (unsigned)(cdrom->location[2] >> 4u) * 10u +
                    (unsigned)(cdrom->location[2] & 0x0fu);
                const size_t lba =
                    (size_t)((minute * 60u + second) * 75u + frame);
                if (lba < 150u ||
                    !psx_disc_get_track_mode(&cdrom->disc, lba - 150u,
                                             &track_mode) ||
                    track_mode != PSX_DISC_AUDIO_2352) {
                    command_error(cdrom);
                    break;
                }
            }
            cdrom->cdda_paused = false;
            cdrom->cdda_play_active = true;
            cdrom->read_active = true;
            if (!load_current_sector(cdrom)) {
                cdrom->cdda_play_active = false;
                cdrom->read_active = false;
                command_error(cdrom);
                break;
            }
            (void)push_response(cdrom, cdrom->drive_status);
            command_complete(cdrom, 3u);
        }
        break;
    case 0x02u: /* Setloc: three BCD MSF bytes. */
        if (cdrom->parameter_count < 3u ||
            !pop_parameter(cdrom, &cdrom->location[0]) ||
            !pop_parameter(cdrom, &cdrom->location[1]) ||
            !pop_parameter(cdrom, &cdrom->location[2]) ||
            !bcd_valid(cdrom->location[0], 99u) ||
            !bcd_valid(cdrom->location[1], 59u) ||
            !bcd_valid(cdrom->location[2], 74u)) {
            command_error(cdrom);
            break;
        }
        if (cdrom->cdda_play_active || cdrom->cdda_paused) {
            cdrom->cdda_play_active = false;
            cdrom->cdda_paused = false;
            cdrom->read_active = false;
            cdrom->cdda_pcm_index = 0u;
            cdrom->drive_status &= (uint8_t)~0x20u;
        }
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x06u: /* ReadN starts a continuous data-sector stream. */
        cdrom->cdda_paused = false;
        cdrom->cdda_pcm_index = 0u;
        cdrom->cdda_play_active = false;
        cdrom->read_active = true;
        if (!load_current_sector(cdrom)) {
            cdrom->read_active = false;
            command_error(cdrom);
            break;
        }
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x08u: /* Stop: acknowledgement now, mechanical completion later. */
    case 0x09u: { /* Pause */
        uint32_t delay;
        if (cdrom->pending_command != 0u) {
            command_error(cdrom);
            break;
        }
        if (command == 0x09u) {
            delay = (cdrom->mode & 0x80u) != 0u
                ? PSX_CDROM_PAUSE_DOUBLE_CYCLES
                : PSX_CDROM_PAUSE_NORMAL_CYCLES;
        } else {
            delay = (cdrom->mode & 0x80u) != 0u
                ? PSX_CDROM_STOP_DOUBLE_CYCLES
                : PSX_CDROM_STOP_NORMAL_CYCLES;
        }
        cdrom->pending_command = command;
        cdrom->command_cycles_remaining = delay;
        if (command == 0x09u && cdrom->cdda_play_active)
            cdrom->cdda_paused = true;
        else if (command == 0x08u) {
            cdrom->cdda_paused = false;
            cdrom->cdda_pcm_index = 0u;
        }
        cdrom->read_active = false;
        cdrom->cdda_play_active = false;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    }
    case 0x13u: /* GetTN : premiere et derniere piste */
        if (!cdrom->disc.mounted) { command_error(cdrom); break; }
        (void)push_response(cdrom, cdrom->drive_status);
        (void)push_response(cdrom, 0x01u);
        (void)push_response(cdrom, (uint8_t)(((cdrom->disc.track_count / 10u) << 4u) | (cdrom->disc.track_count % 10u)));
        command_complete(cdrom, 3u);
        break;
    case 0x14u: { /* GetTD : debut d'une piste (mm:ss) ; piste 0 = fin du disque */
        uint8_t tr = cdrom->parameter_count ? cdrom->parameters[cdrom->parameter_head] : 0u;
        size_t lba = 0u;
        tr = (uint8_t)((tr >> 4u) * 10u + (tr & 15u));
        if (!cdrom->disc.mounted || tr > cdrom->disc.track_count ||
            (tr != 0u && !psx_disc_get_track_start_lba(&cdrom->disc, tr, &lba))) { command_error(cdrom); break; }
        if (tr == 0u) {
            size_t last = 0u;
            (void)psx_disc_get_track_start_lba(&cdrom->disc, cdrom->disc.track_count, &last);
            lba = last + 4500u;
        }
        lba += 150u;
        { unsigned mm = (unsigned)(lba / 4500u), ss = (unsigned)((lba / 75u) % 60u);
          (void)push_response(cdrom, cdrom->drive_status);
          (void)push_response(cdrom, (uint8_t)(((mm / 10u) << 4u) | (mm % 10u)));
          (void)push_response(cdrom, (uint8_t)(((ss / 10u) << 4u) | (ss % 10u))); }
        command_complete(cdrom, 3u);
        break; }
    case 0x0au: /* Init */
        cdrom->drive_status = cdrom->disc.mounted || cdrom->iso_data ? 0x02u : 0u;
        cdrom->request = 0u;
        cdrom->data_index = 0u;
        cdrom->data_count = 0u;
        cdrom->read_active = false;
        cdrom->cdda_play_active = false;
        cdrom->cdda_paused = false;
        cdrom->cdda_pcm_index = 0u;
        cdrom->mode = 0u;
        reset_xa_audio(cdrom);
        cdrom->pending_command = 0u;
        cdrom->command_cycles_remaining = 0u;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        if (cdrom->command_latency_cycles != 0u) { /* seconde reponse (INT2) comme sur la console */
            cdrom->pending_command = 0x0au;
            cdrom->command_cycles_remaining = 40000u;
        }
        break;
    case 0x0du: /* Setfilter: XA file and channel selection. */
        {
            uint8_t old_file = cdrom->xa_filter_file;
            uint8_t old_channel = cdrom->xa_filter_channel;
            if (cdrom->parameter_count < 2u ||
                !pop_parameter(cdrom, &cdrom->xa_filter_file) ||
                !pop_parameter(cdrom, &cdrom->xa_filter_channel)) {
                command_error(cdrom);
                break;
            }
            if (old_file != cdrom->xa_filter_file ||
                old_channel != cdrom->xa_filter_channel)
                reset_xa_audio(cdrom);
        }
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x0eu: /* Setmode */
        {
            uint8_t old_mode = cdrom->mode;
            uint8_t new_mode;
            if (cdrom->parameter_count < 1u ||
                !pop_parameter(cdrom, &new_mode)) {
                command_error(cdrom);
                break;
            }
            cdrom->mode = new_mode;
            if (((old_mode ^ new_mode) & 0x48u) != 0u)
                reset_xa_audio(cdrom);
        }
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x10u: /* GetlocL: current sector header and XA subheader. */
        if (!cdrom->sector_info_valid ||
            cdrom->response_count > PSX_CDROM_FIFO_CAPACITY - 8u) {
            command_error(cdrom);
            break;
        }
        if (cdrom->disc.mounted) {
            if (!cdrom->current_disc_lba_valid ||
                !psx_disc_read_sector_info(&cdrom->disc,
                    cdrom->current_disc_lba, cdrom->sector_header,
                    cdrom->sector_subheader)) {
                command_error(cdrom);
                break;
            }
        } else {
            memcpy(cdrom->sector_header, cdrom->location, 3u);
            cdrom->sector_header[3] = 1u;
            memset(cdrom->sector_subheader, 0,
                   sizeof(cdrom->sector_subheader));
        }
        for (unsigned i = 0u; i < 4u; ++i)
            (void)push_response(cdrom, cdrom->sector_header[i]);
        for (unsigned i = 0u; i < 4u; ++i)
            (void)push_response(cdrom, cdrom->sector_subheader[i]);
        command_complete(cdrom, 3u);
        break;
    case 0x11u: /* GetlocP: track, index, relative MSF, absolute MSF. */
        {
            size_t relative_frames;
            size_t absolute_frames;
            uint8_t track_number = 1u;
            uint8_t index_number = 1u;
            uint8_t position[8];
            if (cdrom->seek_position_valid) {
                const uint32_t at = cdrom->seek_frame;
                size_t rel, abs_;
                uint8_t tn, ix;
                if (at >= 150u && psx_disc_get_track_position(&cdrom->disc, at - 150u, &tn, &ix, &rel, &abs_)) {
                    /* la tete se pose un peu avant la cible : au debut exact d'une piste on lit encore son index 0 */
                    if (ix == 1u && rel == 0u) ix = 0u;
                    position[0] = tn; position[1] = ix;
                    (void)encode_msf_bcd(rel, position + 2u);
                    (void)encode_msf_bcd(abs_, position + 5u);
                    position[0] = (uint8_t)(((tn / 10u) << 4u) | (tn % 10u));
                    for (unsigned i = 0u; i < sizeof(position); ++i) (void)push_response(cdrom, position[i]);
                    command_complete(cdrom, 3u);
                    break;
                }
                position[0] = 1u;
                position[1] = at < 150u ? 0u : 1u;
                (void)encode_msf_bcd(at < 150u ? 150u - at : at - 150u, position + 2u);
                (void)encode_msf_bcd(at, position + 5u);
                for (unsigned i = 0u; i < sizeof(position); ++i) (void)push_response(cdrom, position[i]);
                command_complete(cdrom, 3u);
                break;
            }
            if (!cdrom->sector_info_valid ||
                cdrom->response_count > PSX_CDROM_FIFO_CAPACITY - 8u) {
                command_error(cdrom);
                break;
            }
            if (cdrom->disc.mounted) {
                if (!cdrom->current_disc_lba_valid ||
                    !psx_disc_get_track_position(
                        &cdrom->disc, cdrom->current_disc_lba,
                        &track_number, &index_number, &relative_frames,
                        &absolute_frames)) {
                    command_error(cdrom);
                    break;
                }
            } else {
                unsigned minute = (unsigned)(cdrom->location[0] >> 4u) * 10u +
                                  (unsigned)(cdrom->location[0] & 0x0fu);
                unsigned second = (unsigned)(cdrom->location[1] >> 4u) * 10u +
                                  (unsigned)(cdrom->location[1] & 0x0fu);
                unsigned frame = (unsigned)(cdrom->location[2] >> 4u) * 10u +
                                 (unsigned)(cdrom->location[2] & 0x0fu);
                absolute_frames = ((size_t)minute * 60u + second) * 75u +
                                  frame;
                if (absolute_frames < 150u) {
                    command_error(cdrom);
                    break;
                }
                relative_frames = absolute_frames - 150u;
            }
            position[0] = (uint8_t)(((track_number / 10u) << 4u) | (track_number % 10u));      /* BCD */
            position[1] = index_number;
            if (!encode_msf_bcd(relative_frames, position + 2u) ||
                !encode_msf_bcd(absolute_frames, position + 5u)) {
                command_error(cdrom);
                break;
            }
            for (unsigned i = 0u; i < sizeof(position); ++i)
                (void)push_response(cdrom, position[i]);
            command_complete(cdrom, 3u);
        }
        break;
    case 0x19u: { /* Test : le BIOS lit la version du firmware du lecteur (sous-fonction 0x20). */
        uint8_t sub = 0u;
        if (!pop_parameter(cdrom, &sub) || sub != 0x20u) { command_error(cdrom); break; }
        (void)push_response(cdrom, 0x94u); (void)push_response(cdrom, 0x09u);
        (void)push_response(cdrom, 0x19u); (void)push_response(cdrom, 0xc0u);   /* SCPH-1001 : 1994-09-19, version C0 */
        command_complete(cdrom, 3u);
        break;
    }
    case 0x0bu: case 0x0cu: /* Mute / Demute (audio CD) : sans effet ici */
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x0fu: /* GetParam */
        (void)push_response(cdrom, cdrom->drive_status); (void)push_response(cdrom, cdrom->mode);
        (void)push_response(cdrom, 0u); (void)push_response(cdrom, cdrom->xa_filter_file);
        (void)push_response(cdrom, cdrom->xa_filter_channel);
        command_complete(cdrom, 3u);
        break;
    case 0x1bu: /* ReadS : comme ReadN pour ce modele */
        execute_command(cdrom, 0x06u);
        break;
    case 0x07u: case 0x15u: case 0x16u: case 0x1au: case 0x1eu:
        /* MotorOn, SeekL, SeekP, GetID, ReadTOC : premiere reponse (INT3) tout de suite, la seconde (INT2) plus tard. */
        if (cdrom->pending_command != 0u) { command_error(cdrom); break; }
        if (command == 0x1au && !cdrom->disc.mounted) {          /* GetID sans disque : INT5 avec 'pas de disque' */
            cdrom->drive_status |= 0x01u;
            (void)push_response(cdrom, 0x08u); (void)push_response(cdrom, 0x40u);
            for (int i = 0; i < 6; ++i) (void)push_response(cdrom, 0u);
            command_complete(cdrom, 5u);
            break;
        }
        if (command == 0x07u || command == 0x1au) cdrom->drive_status |= 0x02u;   /* moteur en marche */
        if (command == 0x15u || command == 0x16u) {
            const uint8_t *const l = cdrom->location;
            cdrom->seek_frame = (((l[0] >> 4u) * 10u + (l[0] & 15u)) * 60u + (l[1] >> 4u) * 10u + (l[1] & 15u)) * 75u + (l[2] >> 4u) * 10u + (l[2] & 15u);
            cdrom->seek_position_valid = true;
        }
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        cdrom->pending_command = command;
        cdrom->command_cycles_remaining = command == 0x1au ? 50000u : 200000u;
        break;
    default:
        command_error(cdrom);
        break;
    }
}

bool psx_cdrom_init(PsxCdrom *cdrom)
{
    if (!cdrom) return false;
    memset(cdrom, 0, sizeof(*cdrom));
    psx_cdrom_reset(cdrom);
    cdrom->initialized = true;
    return true;
}

void psx_cdrom_reset(PsxCdrom *cdrom)
{
    if (!cdrom) return;
    cdrom->index = 0u;
    cdrom->parameter_head = 0u;
    cdrom->parameter_count = 0u;
    cdrom->response_head = 0u;
    cdrom->response_count = 0u;
    cdrom->interrupt_enable = 0u;
    cdrom->interrupt_flags = 0u;
    cdrom->request = 0u;
    cdrom->drive_status = 0u;
    cdrom->data_index = 0u;
    cdrom->data_count = 0u;
    cdrom->read_active = false;
    cdrom->cdda_play_active = false;
    cdrom->cdda_paused = false;
    cdrom->cdda_pcm_index = 0u;
    cdrom->mode = 0u;
    cdrom->xa_filter_file = 0u;
    cdrom->xa_filter_channel = 0u;
    reset_xa_audio(cdrom);
    cdrom->pending_command = 0u;
    cdrom->command_cycles_remaining = 0u;
    cdrom->location[0] = 0u;
    cdrom->location[1] = 0u;
    cdrom->location[2] = 0u;
    memset(&cdrom->xa_subheader, 0, sizeof(cdrom->xa_subheader));
    cdrom->xa_subheader_valid = false;
    cdrom->sector_info_valid = false;
    cdrom->current_disc_lba = 0u;
    cdrom->current_disc_lba_valid = false;
    cdrom->seek_position_valid = false;
    memset(cdrom->sector_header, 0, sizeof(cdrom->sector_header));
    memset(cdrom->sector_subheader, 0, sizeof(cdrom->sector_subheader));
}

bool psx_cdrom_mount_iso(PsxCdrom *cdrom, const uint8_t *image, size_t size)
{
    if (!cdrom || !cdrom->initialized || !image || size == 0u ||
        (size % PSX_CDROM_SECTOR_SIZE) != 0u) return false;
    psx_disc_unmount(&cdrom->disc);
    cdrom->iso_data = image;
    cdrom->iso_size = size;
    cdrom->data_index = 0u;
    cdrom->data_count = 0u;
    cdrom->read_active = false;
    cdrom->cdda_play_active = false;
    cdrom->cdda_paused = false;
    cdrom->cdda_pcm_index = 0u;
    clear_sector_info(cdrom);
    reset_xa_audio(cdrom);
    cdrom->drive_status &= (uint8_t)~0x01u;
    return true;
}

bool psx_cdrom_mount_disc(PsxCdrom *cdrom, const PsxDiscImage *disc)
{
    if (!cdrom || !cdrom->initialized || !disc || !disc->mounted ||
        (!disc->source && !disc->read_at) || disc->sector_count == 0u)
        return false;
    cdrom->disc = *disc;
    cdrom->iso_data = NULL;
    cdrom->iso_size = 0u;
    cdrom->data_index = 0u;
    cdrom->data_count = 0u;
    cdrom->read_active = false;
    cdrom->cdda_play_active = false;
    cdrom->cdda_paused = false;
    cdrom->cdda_pcm_index = 0u;
    clear_sector_info(cdrom);
    reset_xa_audio(cdrom);
    cdrom->drive_status &= (uint8_t)~0x01u;
    return true;
}

bool psx_cdrom_mount_cue(PsxCdrom *cdrom, const char *cue_text,
                         size_t cue_size, const uint8_t *bin_data,
                         size_t bin_size)
{
    PsxDiscImage disc;
    return cdrom && cdrom->initialized &&
           psx_disc_mount_cue(&disc, cue_text, cue_size, bin_data, bin_size) &&
           psx_cdrom_mount_disc(cdrom, &disc);
}

void psx_cdrom_unmount(PsxCdrom *cdrom)
{
    if (!cdrom || !cdrom->initialized) return;
    cdrom->iso_data = NULL;
    cdrom->iso_size = 0u;
    psx_disc_unmount(&cdrom->disc);
    cdrom->data_index = 0u;
    cdrom->data_count = 0u;
    cdrom->read_active = false;
    cdrom->cdda_play_active = false;
    cdrom->cdda_paused = false;
    cdrom->cdda_pcm_index = 0u;
    clear_sector_info(cdrom);
    reset_xa_audio(cdrom);
    cdrom->drive_status |= 0x01u;
    cdrom->drive_status &= (uint8_t)~0x20u;
    cdrom->interrupt_flags &= (uint8_t)~0x01u;
}

bool psx_cdrom_advance_sector(PsxCdrom *cdrom)
{
    if (!cdrom || !cdrom->initialized || !cdrom->read_active ||
        (cdrom->data_count != 0u && cdrom->command_latency_cycles == 0u))
        return false;   /* avec une latence materielle, un secteur non lu est ecrase par le suivant, comme sur la console */
    increment_location(cdrom);
    if (!load_current_sector(cdrom)) {
        const bool was_cdda = cdrom->cdda_play_active;
        cdrom->read_active = false;
        cdrom->cdda_play_active = false;
        cdrom->cdda_paused = false;
        cdrom->drive_status &= (uint8_t)~0x20u;
        if (was_cdda) {
            /* Reaching the end of a CDDA track/disc is normal playback
               completion, not a failed data-sector read. */
            cdrom->drive_status &= (uint8_t)~0x01u;
            command_complete(cdrom, 3u);
        } else {
            if (cdrom->command_latency_cycles == 0u) cdrom->drive_status |= 0x01u;
            else (void)push_response(cdrom, (uint8_t)(cdrom->drive_status | 0x01u));
            command_complete(cdrom, 5u);
        }
        return false;
    }
    return true;
}

uint32_t psx_cdrom_sector_period_cycles(const PsxCdrom *cdrom)
{
    if (!cdrom || !cdrom->initialized) return 0u;
    /* CDDA is a fixed-rate 44.1 kHz stream: keep its 588-frame sector
       cadence at 75 Hz even when data reads use the double-speed mode. */
    if (cdrom->cdda_play_active)
        return PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES;
    return (cdrom->mode & 0x80u) != 0u
        ? PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES
        : PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES;
}

void psx_cdrom_set_command_latency(PsxCdrom *cdrom, uint32_t cycles)
{
    if (cdrom) cdrom->command_latency_cycles = cycles;
}

void psx_cdrom_advance_cycles(PsxCdrom *cdrom, uint32_t cycles)
{
    if (cdrom && cdrom->int1_due && !cdrom->read_active) cdrom->int1_due = false;
    if (cdrom && cdrom->initialized && cdrom->int1_due && !cdrom->delayed_command_active &&
        cdrom->pending_command == 0u && (cdrom->interrupt_flags & 0x1fu) == 0u) {
        if (cdrom->int1_delay > cycles) { cdrom->int1_delay -= cycles; return; }
        cdrom->int1_delay = 0u;
        cdrom->int1_due = false;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 1u);
    }
    if (cdrom && cdrom->initialized && cdrom->delayed_command_active) {
        if (cycles < cdrom->delayed_command_cycles) {
            cdrom->delayed_command_cycles -= cycles;
            return;
        }
        cycles -= cdrom->delayed_command_cycles;
        cdrom->delayed_command_active = false;
        cdrom->delayed_command_cycles = 0u;
        execute_command(cdrom, cdrom->delayed_command);
        if (cdrom->pending_command != 0u && cycles != 0u) { /* le delai de la 2e reponse court a partir de maintenant */ }
        return;
    }
    if (!cdrom || !cdrom->initialized ||
        cdrom->pending_command == 0u)
        return;
    if (cycles < cdrom->command_cycles_remaining) {
        cdrom->command_cycles_remaining -= cycles;
        return;
    }

    if (cdrom->pending_command >= 0x15u || cdrom->pending_command == 0x07u || cdrom->pending_command == 0x0au || ((cdrom->pending_command == 0x08u || cdrom->pending_command == 0x09u) && cdrom->command_latency_cycles != 0u)) {
        /* Une seconde reponse ne doit pas arriver tant que le BIOS n'a pas acquitte la premiere interruption. */
        if ((cdrom->interrupt_flags & 0x1fu) != 0u) { cdrom->command_cycles_remaining = 1u; return; }
    }
    cdrom->command_cycles_remaining = 0u;
    if (cdrom->pending_command == 0x1au) {          /* GetID : disque de donnees Mode 2 licencie (region SCEA) */
        const uint8_t id[8] = { 0x02u, 0x00u, 0x20u, 0x00u, 'S', 'C', 'E', 'A' };
        cdrom->pending_command = 0u;
        for (unsigned i = 0u; i < 8u; ++i) (void)push_response(cdrom, id[i]);
        command_complete(cdrom, 2u);
        return;
    }
    if (cdrom->pending_command == 0x09u) {
        cdrom->read_active = false;
        cdrom->drive_status &= (uint8_t)~0x20u;
        cdrom->drive_status |= 0x02u;
    } else if (cdrom->pending_command == 0x08u) {
        cdrom->read_active = false;
        cdrom->drive_status &= (uint8_t)~0x22u;
        cdrom->data_index = 0u;
        cdrom->data_count = 0u;
        cdrom->request = 0u;
    }
    cdrom->pending_command = 0u;
    (void)push_response(cdrom, cdrom->drive_status);
    command_complete(cdrom, 2u);
}

bool psx_cdrom_read_data32(PsxCdrom *cdrom, uint32_t *value)
{
    uint32_t word = 0u;
    if (!cdrom || !cdrom->initialized || !value ||
        (cdrom->request & 0x80u) == 0u || cdrom->data_count < 4u)
        return false;

    for (unsigned byte = 0u; byte < 4u; ++byte) {
        word |= (uint32_t)cdrom->sector_data[cdrom->data_index++] <<
                (byte * 8u);
        --cdrom->data_count;
    }
    if (cdrom->data_count == 0u)
        cdrom->drive_status &= (uint8_t)~0x20u;
    *value = word;
    return true;
}

bool psx_cdrom_irq_output(const PsxCdrom *cdrom)
{
    return cdrom && cdrom->initialized &&
           (cd_irq_number(cdrom->interrupt_flags) & cdrom->interrupt_enable & 0x1fu) != 0u;
}

/* Registres du lecteur de CD, comme sur la console (0x1f801800..3, selon l'index du registre 0) :
 *  lecture  1801 : file de reponses (tous index)     1802 : file de donnees (tous index)
 *           1803 : index 0/2 -> masque d'IRQ, index 1/3 -> drapeaux d'IRQ
 *  ecriture 1801 : index 0 -> commande
 *           1802 : index 0 -> parametre, index 1 -> masque d'IRQ
 *           1803 : index 0 -> requete (bit 7 = donnees), index 1 -> acquittement (bit 6 : vider les parametres) */
bool psx_cdrom_read8(PsxCdrom *cdrom, uint32_t address, uint8_t *value)
{
    unsigned reg;
    if (!cdrom || !cdrom->initialized || !value ||
        address < PSX_CDROM_BASE_ADDR ||
        address >= PSX_CDROM_BASE_ADDR + 4u) return false;
    reg = (unsigned)(address - PSX_CDROM_BASE_ADDR);
    switch (reg) {
    case 0u:
        *value = cdrom_status(cdrom);
        return true;
    case 1u:
        if (cdrom->response_count != 0u) {
            *value = cdrom->responses[cdrom->response_head];
            cdrom->response_head = (uint8_t)(
                (cdrom->response_head + 1u) % PSX_CDROM_FIFO_CAPACITY);
            --cdrom->response_count;
        } else {
            *value = 0u;
        }
        return true;
    case 2u:
        if ((cdrom->request & 0x80u) != 0u && cdrom->data_count != 0u) {
            *value = cdrom->sector_data[cdrom->data_index++];
            --cdrom->data_count;
            if (cdrom->data_count == 0u)
                cdrom->drive_status &= (uint8_t)~0x20u;
        } else {
            *value = 0u;
        }
        return true;
    case 3u:
        if ((cdrom->index & 1u) == 0u)
            *value = (uint8_t)(cdrom->interrupt_enable | 0xe0u);
        else
            *value = (uint8_t)(cd_irq_number(cdrom->interrupt_flags) | 0xe0u);
        return true;
    default:
        return false;
    }
}

bool psx_cdrom_write8(PsxCdrom *cdrom, uint32_t address, uint8_t value)
{
    unsigned reg;
    if (!cdrom || !cdrom->initialized ||
        address < PSX_CDROM_BASE_ADDR ||
        address >= PSX_CDROM_BASE_ADDR + 4u) return false;
    reg = (unsigned)(address - PSX_CDROM_BASE_ADDR);
    switch (reg) {
    case 0u:
        cdrom->index = (uint8_t)(value & 3u);
        return true;
    case 1u:
        if (cdrom->index == 0u) {
            if (cdrom->command_latency_cycles == 0u) {
                execute_command(cdrom, value);
            } else {
                cdrom->delayed_command = value;
                cdrom->delayed_command_cycles = cdrom->command_latency_cycles;
                cdrom->delayed_command_active = true;
            }
        }
        return true;
    case 2u:
        if (cdrom->index == 0u) {
            uint8_t tail;
            if (cdrom->parameter_count >= PSX_CDROM_FIFO_CAPACITY)
                return false;
            tail = (uint8_t)((cdrom->parameter_head +
                              cdrom->parameter_count) %
                             PSX_CDROM_FIFO_CAPACITY);
            cdrom->parameters[tail] = value;
            ++cdrom->parameter_count;
        } else if (cdrom->index == 1u) {
            cdrom->interrupt_enable = (uint8_t)(value & 0x1fu);
        }
        return true;
    case 3u:
        if (cdrom->index == 0u) {
            cdrom->request = value;
            if ((value & 0x80u) == 0u && cdrom->data_index != 0u && cdrom->data_count != 0u) { /* BFRD=0 : le tampon de donnees entame est vide */
                cdrom->data_count = 0u; cdrom->drive_status &= (uint8_t)~0x20u;
            }
        } else if (cdrom->index == 1u) {
            {
                const uint8_t cur = cd_irq_number(cdrom->interrupt_flags);
                if (cur != 0u && (value & cur) == cur)
                    cdrom->interrupt_flags &= (uint8_t)~(1u << (cur - 1u));
            }
            if ((value & 0x40u) != 0u) {
                cdrom->parameter_head = 0u;
                cdrom->parameter_count = 0u;
            }
        }
        return true;
    default:
        return false;
    }
}


bool psx_cdrom_get_xa_audio_format(const PsxCdrom *cdrom,
                                   PsxDiscXaAudioFormat *format)
{
    if (!cdrom || !cdrom->initialized || !cdrom->xa_subheader_valid)
        return false;
    return psx_disc_xa_audio_format(&cdrom->xa_subheader, format);
}


bool psx_cdrom_xa_sector_matches_filter(const PsxCdrom *cdrom)
{
    PsxDiscXaAudioFormat format;
    return cdrom && cdrom->initialized && cdrom->xa_subheader_valid &&
           psx_disc_xa_audio_format(&cdrom->xa_subheader, &format) &&
           cdrom->xa_subheader.file == cdrom->xa_filter_file &&
           cdrom->xa_subheader.channel == cdrom->xa_filter_channel;
}


bool psx_cdrom_read_cdda_sample(PsxCdrom *cdrom, int16_t *left,
                                int16_t *right)
{
    if (!cdrom || !cdrom->initialized || !cdrom->cdda_play_active ||
        !left || !right ||
        cdrom->cdda_pcm_index >= PSX_CDROM_CDDA_SECTOR_FRAMES)
        return false;
    *left = cdrom->cdda_pcm_left[cdrom->cdda_pcm_index];
    *right = cdrom->cdda_pcm_right[cdrom->cdda_pcm_index];
    ++cdrom->cdda_pcm_index;
    return true;
}

bool psx_cdrom_read_xa_audio(PsxCdrom *cdrom, int16_t *left, int16_t *right,
                             size_t max_frames, size_t *frames_read,
                             uint16_t *sample_rate_hz)
{
    size_t count;
    uint16_t read_rate;
    if (!cdrom || !cdrom->initialized || !left || !right ||
        !frames_read || !sample_rate_hz)
        return false;

    read_rate = cdrom->xa_pcm_sample_rate != 0u
        ? cdrom->xa_pcm_sample_rate : cdrom->xa_audio_clock_rate_hz;
    count = max_frames < cdrom->xa_pcm_count
        ? max_frames : cdrom->xa_pcm_count;
    if (cdrom->xa_pcm_segment_count != 0u) {
        PsxCdromXaPcmSegment *segment =
            xa_pcm_segment_at(cdrom, 0u);
        if (count > segment->frames) count = segment->frames;
        read_rate = segment->sample_rate_hz;
    }
    for (size_t i = 0u; i < count; ++i) {
        size_t index = ((size_t)cdrom->xa_pcm_head + i) %
                       PSX_CDROM_XA_PCM_QUEUE_FRAMES;
        left[i] = cdrom->xa_pcm_left[index];
        right[i] = cdrom->xa_pcm_right[index];
    }
    cdrom->xa_pcm_head = (uint16_t)(
        ((size_t)cdrom->xa_pcm_head + count) %
        PSX_CDROM_XA_PCM_QUEUE_FRAMES);
    cdrom->xa_pcm_count = (uint16_t)(cdrom->xa_pcm_count - count);
    if (cdrom->xa_audio_due_frames > count)
        cdrom->xa_audio_due_frames -= (uint32_t)count;
    else
        cdrom->xa_audio_due_frames = 0u;

    if (cdrom->xa_pcm_segment_count != 0u && count != 0u) {
        PsxCdromXaPcmSegment *segment = xa_pcm_segment_at(cdrom, 0u);
        segment->frames -= (uint32_t)count;
        if (segment->frames == 0u) {
            memset(segment, 0, sizeof(*segment));
            cdrom->xa_pcm_segment_head = (uint8_t)(
                (cdrom->xa_pcm_segment_head + 1u) %
                PSX_CDROM_XA_PCM_SEGMENTS);
            --cdrom->xa_pcm_segment_count;
        }
    }

    *frames_read = count;
    /* The rate describes the frames just returned, even when this read
       drains the final queued segment. */
    *sample_rate_hz = count != 0u ? read_rate : 0u;
    if (cdrom->xa_pcm_count == 0u) {
        cdrom->xa_pcm_head = 0u;
        cdrom->xa_pcm_sample_rate = 0u;
        cdrom->xa_pcm_segment_head = 0u;
        cdrom->xa_pcm_segment_count = 0u;
        /* Keep the last cadence active so an empty source is counted as
           underrun until a new XA segment arrives. A zero-frame poll must
           not erase that cadence before the next sector is decoded. */
        if (count != 0u)
            cdrom->xa_audio_clock_rate_hz = read_rate;
    } else if (cdrom->xa_pcm_segment_count != 0u) {
        cdrom->xa_pcm_sample_rate =
            xa_pcm_segment_at(cdrom, 0u)->sample_rate_hz;
        cdrom->xa_audio_clock_rate_hz =
            xa_pcm_rate_at_offset(cdrom, cdrom->xa_audio_due_frames);
    } else {
        /* Compatibility for callers that populate the legacy PCM queue. */
        cdrom->xa_pcm_sample_rate = cdrom->xa_pcm_count != 0u
            ? read_rate : 0u;
    }
    return true;
}


void psx_cdrom_advance_xa_audio_cycles(PsxCdrom *cdrom, uint32_t cycles)
{
    uint64_t remaining_cycles = cycles;
    if (!cdrom || !cdrom->initialized || cycles == 0u ||
        cdrom->xa_audio_clock_rate_hz == 0u)
        return;

    /* Legacy queues have no segment metadata; retain their original clock. */
    if (cdrom->xa_pcm_segment_count == 0u) {
        uint64_t accumulated = cdrom->xa_audio_clock_phase +
            remaining_cycles * cdrom->xa_audio_clock_rate_hz;
        uint64_t elapsed_frames = accumulated / PSX_CDROM_SYSTEM_CLOCK_HZ;
        uint32_t available = cdrom->xa_pcm_count > cdrom->xa_audio_due_frames
            ? (uint32_t)cdrom->xa_pcm_count - cdrom->xa_audio_due_frames : 0u;
        cdrom->xa_audio_clock_phase =
            accumulated % PSX_CDROM_SYSTEM_CLOCK_HZ;
        if (elapsed_frames > available) {
            uint64_t missing = elapsed_frames - available;
            uint64_t total = (uint64_t)cdrom->xa_audio_underrun_frames + missing;
            cdrom->xa_audio_underrun_frames = total > UINT32_MAX
                ? UINT32_MAX : (uint32_t)total;
            cdrom->xa_audio_due_frames += available;
        } else {
            cdrom->xa_audio_due_frames += (uint32_t)elapsed_frames;
        }
        return;
    }

    while (remaining_cycles != 0u) {
        uint32_t offset = cdrom->xa_audio_due_frames;
        PsxCdromXaPcmSegment *active = NULL;
        uint32_t segment_remaining = 0u;
        uint16_t rate;
        for (uint8_t i = 0u; i < cdrom->xa_pcm_segment_count; ++i) {
            PsxCdromXaPcmSegment *segment = xa_pcm_segment_at(cdrom, i);
            if (offset < segment->frames) {
                active = segment;
                segment_remaining = segment->frames - offset;
                break;
            }
            offset -= segment->frames;
        }

        if (active == NULL) {
            rate = cdrom->xa_audio_clock_rate_hz;
            {
                uint64_t accumulated = cdrom->xa_audio_clock_phase +
                    remaining_cycles * rate;
                uint64_t missing = accumulated / PSX_CDROM_SYSTEM_CLOCK_HZ;
                uint64_t total = (uint64_t)cdrom->xa_audio_underrun_frames +
                                 missing;
                cdrom->xa_audio_clock_phase =
                    accumulated % PSX_CDROM_SYSTEM_CLOCK_HZ;
                cdrom->xa_audio_underrun_frames = total > UINT32_MAX
                    ? UINT32_MAX : (uint32_t)total;
            }
            break;
        }

        rate = active->sample_rate_hz;
        cdrom->xa_audio_clock_rate_hz = rate;
        {
            uint64_t accumulated = cdrom->xa_audio_clock_phase +
                remaining_cycles * rate;
            uint64_t elapsed = accumulated / PSX_CDROM_SYSTEM_CLOCK_HZ;
            if (elapsed < segment_remaining) {
                cdrom->xa_audio_due_frames += (uint32_t)elapsed;
                cdrom->xa_audio_clock_phase =
                    accumulated % PSX_CDROM_SYSTEM_CLOCK_HZ;
                break;
            }
            {
                uint64_t needed = (uint64_t)segment_remaining *
                                  PSX_CDROM_SYSTEM_CLOCK_HZ;
                uint64_t cycles_to_boundary =
                    needed > cdrom->xa_audio_clock_phase
                    ? (needed - cdrom->xa_audio_clock_phase + rate - 1u) /
                      rate : 0u;
                if (cycles_to_boundary > remaining_cycles) {
                    cdrom->xa_audio_due_frames += (uint32_t)elapsed;
                    cdrom->xa_audio_clock_phase =
                        accumulated % PSX_CDROM_SYSTEM_CLOCK_HZ;
                    break;
                }
                cdrom->xa_audio_due_frames += segment_remaining;
                remaining_cycles -= cycles_to_boundary;
                /* The boundary is quantized to a PS1 cycle; at most one
                   cycle of fractional timing is rounded at a rate change. */
                cdrom->xa_audio_clock_phase = 0u;
            }
        }
    }
}

bool psx_cdrom_read_xa_audio_timed(PsxCdrom *cdrom, int16_t *left,
                                   int16_t *right, size_t max_frames,
                                   size_t *frames_read,
                                   uint16_t *sample_rate_hz)
{
    size_t allowed;
    if (!cdrom || !cdrom->initialized || !left || !right ||
        !frames_read || !sample_rate_hz)
        return false;
    allowed = max_frames < cdrom->xa_audio_due_frames
        ? max_frames : cdrom->xa_audio_due_frames;
    if (cdrom->xa_pcm_segment_count != 0u &&
        allowed > xa_pcm_segment_at(cdrom, 0u)->frames)
        allowed = xa_pcm_segment_at(cdrom, 0u)->frames;
    if (!psx_cdrom_read_xa_audio(cdrom, left, right, allowed,
                                 frames_read, sample_rate_hz))
        return false;
    return true;
}
