#include "dreampsx/cdrom.h"
#include <string.h>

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

static bool bcd_valid(uint8_t value, unsigned maximum)
{
    const unsigned high = (unsigned)(value >> 4u);
    const unsigned low = (unsigned)(value & 0x0fu);
    return high <= 9u && low <= 9u && high * 10u + low <= maximum;
}

static void command_error(PsxCdrom *cdrom)
{
    cdrom->drive_status |= 0x01u;
    (void)push_response(cdrom, cdrom->drive_status);
    command_complete(cdrom, 5u);
}


static void reset_cdda_audio(PsxCdrom *cdrom)
{
    cdrom->cdda_pcm_head = 0u;
    cdrom->cdda_pcm_count = 0u;
    cdrom->cdda_dropped_sectors = 0u;
    cdrom->cdda_sector_cycle_phase = 0u;
    cdrom->cdda_active = false;
}

static bool cdda_queue_sector(PsxCdrom *cdrom)
{
    int16_t samples[PSX_CDROM_CDDA_SECTOR_FRAMES * 2u];
    size_t frames = 0u;
    unsigned minute = (unsigned)(cdrom->location[0] >> 4u) * 10u + (unsigned)(cdrom->location[0] & 0x0fu);
    unsigned second = (unsigned)(cdrom->location[1] >> 4u) * 10u + (unsigned)(cdrom->location[1] & 0x0fu);
    unsigned frame = (unsigned)(cdrom->location[2] >> 4u) * 10u + (unsigned)(cdrom->location[2] & 0x0fu);
    unsigned absolute = minute * 60u * 75u + second * 75u + frame;
    size_t lba, tail;
    PsxDiscTrackMode mode;
    if (absolute < 150u) return false;
    lba = absolute - 150u;
    if (!psx_disc_get_track_mode(&cdrom->disc, lba, &mode) || mode != PSX_DISC_AUDIO_2352)
        return false;
    if (cdrom->cdda_pcm_count > PSX_CDROM_CDDA_QUEUE_FRAMES - PSX_CDROM_CDDA_SECTOR_FRAMES) {
        ++cdrom->cdda_dropped_sectors;
    } else {
        if (!psx_cdrom_read_cdda_sector(cdrom, lba, samples, PSX_CDROM_CDDA_SECTOR_FRAMES, &frames) ||
            frames != PSX_CDROM_CDDA_SECTOR_FRAMES) return false;
        tail = ((size_t)cdrom->cdda_pcm_head + cdrom->cdda_pcm_count) % PSX_CDROM_CDDA_QUEUE_FRAMES;
        for (size_t i = 0u; i < frames; ++i) {
            const size_t slot = (tail + i) % PSX_CDROM_CDDA_QUEUE_FRAMES;
            cdrom->cdda_pcm[slot * 2u] = samples[i * 2u];
            cdrom->cdda_pcm[slot * 2u + 1u] = samples[i * 2u + 1u];
        }
        cdrom->cdda_pcm_count = (uint16_t)(cdrom->cdda_pcm_count + frames);
    }
    {
        unsigned next = absolute + 1u;
        unsigned mm = next / (60u * 75u);
        unsigned ss = (next / 75u) % 60u;
        unsigned ff = next % 75u;
        if (mm > 99u) return false;
        cdrom->location[0] = (uint8_t)(((mm / 10u) << 4u) | (mm % 10u));
        cdrom->location[1] = (uint8_t)(((ss / 10u) << 4u) | (ss % 10u));
        cdrom->location[2] = (uint8_t)(((ff / 10u) << 4u) | (ff % 10u));
    }
    return true;
}

static void reset_xa_audio(PsxCdrom *cdrom)
{
    memset(cdrom->xa_streams, 0, sizeof(cdrom->xa_streams));
    cdrom->xa_stream_replace_index = 0u;
    cdrom->xa_pcm_head = 0u;
    cdrom->xa_pcm_count = 0u;
    cdrom->xa_pcm_sample_rate = 0u;
    cdrom->xa_dropped_sectors = 0u;
    cdrom->xa_audio_clock_phase = 0u;
    cdrom->xa_audio_clock_rate_hz = 0u;
    cdrom->xa_audio_due_frames = 0u;
    cdrom->xa_audio_underrun_frames = 0u;
}

/* Returns true when the sector is consumed by XA, including a bounded-queue drop. */
static bool queue_xa_sector(PsxCdrom *cdrom, bool enqueue_audio)
{
    PsxDiscXaAudioFormat format;
    PsxXaAdpcmState next_state[2];
    PsxCdromXaStreamContext *stream = NULL;
    size_t stream_index = 0u;
    size_t frames = 0u;
    size_t tail;

    if (!psx_cdrom_get_xa_audio_format(cdrom, &format)) return false;
    /* XA sectors from different file/channel pairs may be interleaved.
     * Each stream therefore owns independent ADPCM predictor history.
     */
    for (size_t i = 0u; i < PSX_CDROM_XA_STREAM_CONTEXTS; ++i) {
        PsxCdromXaStreamContext *candidate = &cdrom->xa_streams[i];
        if (candidate->valid &&
            candidate->file == cdrom->xa_subheader.file &&
            candidate->channel == cdrom->xa_subheader.channel) {
            stream = candidate;
            stream_index = i;
            break;
        }
        if (!candidate->valid && !stream) {
            stream = candidate;
            stream_index = i;
        }
    }
    if (!stream) {
        stream_index = cdrom->xa_stream_replace_index %
                       PSX_CDROM_XA_STREAM_CONTEXTS;
        stream = &cdrom->xa_streams[stream_index];
        cdrom->xa_stream_replace_index = (uint8_t)(
            (stream_index + 1u) % PSX_CDROM_XA_STREAM_CONTEXTS);
    }
    if (stream->valid && stream->file == cdrom->xa_subheader.file &&
        stream->channel == cdrom->xa_subheader.channel &&
        stream->coding == cdrom->xa_subheader.coding) {
        next_state[0] = stream->decoder_state[0];
        next_state[1] = stream->decoder_state[1];
    } else {
        psx_xa_adpcm_reset(&next_state[0]);
        psx_xa_adpcm_reset(&next_state[1]);
    }
    if (format.bits_per_sample == 4u)
        frames = format.channels == 1u ? 4032u : 2016u;
    else if (format.bits_per_sample == 8u)
        frames = format.channels == 1u ? 2016u : 1008u;

    {
        const bool queue_has_room = enqueue_audio &&
            frames <= PSX_CDROM_XA_PCM_QUEUE_FRAMES - cdrom->xa_pcm_count &&
            (cdrom->xa_pcm_count == 0u ||
             cdrom->xa_pcm_sample_rate == format.sample_rate_hz);
        /* Decode overflow sectors into the reserved scratch tail. Even when
         * PCM cannot be queued, predictor history must advance so the next
         * sector of this stream starts from the correct ADPCM state.
         */
        int16_t *decode_left;
        int16_t *decode_right;
        if (queue_has_room) {
            tail = ((size_t)cdrom->xa_pcm_head + cdrom->xa_pcm_count) %
                   PSX_CDROM_XA_PCM_QUEUE_FRAMES;
            decode_left = cdrom->xa_pcm_left + tail;
            decode_right = cdrom->xa_pcm_right + tail;
        } else {
            tail = PSX_CDROM_XA_PCM_QUEUE_FRAMES;
            decode_left = cdrom->xa_pcm_left + tail;
            decode_right = cdrom->xa_pcm_right + tail;
        }
        if (!psx_xa_adpcm_decode_sector(
                cdrom->sector_data, cdrom->data_count, &format, next_state,
                decode_left, decode_right,
                PSX_CDROM_XA_PCM_STORAGE_FRAMES - tail, &frames))
            return false;

        if (queue_has_room) {
            /* The storage arrays include one sector of mirrored tail room,
             * allowing a contiguous decode even when the ring write wraps.
             */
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
            cdrom->xa_pcm_count = (uint16_t)(cdrom->xa_pcm_count + frames);
        } else if (enqueue_audio) {
            ++cdrom->xa_dropped_sectors;
        }
    }
    stream->file = cdrom->xa_subheader.file;
    stream->channel = cdrom->xa_subheader.channel;
    stream->coding = cdrom->xa_subheader.coding;
    stream->decoder_state[0] = next_state[0];
    stream->decoder_state[1] = next_state[1];
    stream->valid = true;
    return true;
}

static bool load_current_sector(PsxCdrom *cdrom)
{
    PsxDiscTrackMode sector_mode = PSX_DISC_MODE1_2048;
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
    if (cdrom->disc.mounted) {
        if (!psx_disc_get_track_mode(&cdrom->disc, offset, &sector_mode))
            return false;
        if (sector_mode == PSX_DISC_MODE2_2352 &&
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
    } else {
        offset *= PSX_CDROM_SECTOR_SIZE;
        if (offset > cdrom->iso_size ||
            cdrom->iso_size - offset < PSX_CDROM_SECTOR_SIZE)
            return false;
        memcpy(cdrom->sector_data, cdrom->iso_data + offset,
               PSX_CDROM_SECTOR_SIZE);
        cdrom->data_count = PSX_CDROM_SECTOR_SIZE;
    }
    cdrom->data_index = 0u;
    cdrom->current_sector_mode =
        cdrom->disc.mounted && sector_mode == PSX_DISC_MODE2_2352 ? 2u : 1u;
    cdrom->current_sector_valid = true;

    /* XA audio+realtime sectors bypass the CPU FIFO when enabled.
     * Decode even filtered-out streams to keep their ADPCM predictors in
     * step with the disc's interleaving; only matching sectors enter PCM.
     */
    if (cdrom->xa_subheader_valid &&
        (cdrom->xa_subheader.submode & 0x44u) == 0x44u) {
        const bool filter_enabled = (cdrom->mode & 0x08u) != 0u;
        const bool filter_match = psx_cdrom_xa_sector_matches_filter(cdrom);
        if ((cdrom->mode & 0x40u) != 0u) {
            if (queue_xa_sector(cdrom, !filter_enabled || filter_match))
                cdrom->data_count = 0u;
        } else if (filter_enabled && !filter_match) {
            cdrom->data_count = 0u;
        }
    }

    cdrom->drive_status &= (uint8_t)~0x01u;
    cdrom->drive_status |= 0x22u;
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

static bool location_is_on_disc(const PsxCdrom *cdrom)
{
    unsigned minute, second, frame;
    size_t sector_count;
    uint64_t absolute_frame, lba;

    if (!cdrom || !bcd_valid(cdrom->location[0], 99u) ||
        !bcd_valid(cdrom->location[1], 59u) ||
        !bcd_valid(cdrom->location[2], 74u))
        return false;
    minute = (unsigned)(cdrom->location[0] >> 4u) * 10u +
             (unsigned)(cdrom->location[0] & 0x0fu);
    second = (unsigned)(cdrom->location[1] >> 4u) * 10u +
             (unsigned)(cdrom->location[1] & 0x0fu);
    frame = (unsigned)(cdrom->location[2] >> 4u) * 10u +
            (unsigned)(cdrom->location[2] & 0x0fu);
    absolute_frame = (uint64_t)minute * 60u * 75u +
                     (uint64_t)second * 75u + frame;
    if (absolute_frame < 150u) return false;
    lba = absolute_frame - 150u;
    if (cdrom->disc.mounted)
        sector_count = cdrom->disc.sector_count;
    else if (cdrom->iso_data)
        sector_count = cdrom->iso_size / PSX_CDROM_SECTOR_SIZE;
    else
        return false;
    return lba < sector_count;
}

static void execute_command(PsxCdrom *cdrom, uint8_t command)
{
    switch (command) {
    case 0x01u: /* Getstat */
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x03u: { /* Play: begin CD-DA at current position or selected track. */
        size_t start_lba;
        PsxDiscTrackMode track_mode;
        if (!cdrom->disc.mounted || cdrom->pending_command != 0u ||
            cdrom->parameter_count > 1u) {
            command_error(cdrom);
            break;
        }
        if (cdrom->parameter_count == 1u) {
            uint8_t requested_track;
            if (!pop_parameter(cdrom, &requested_track) ||
                !bcd_valid(requested_track, 99u)) {
                command_error(cdrom);
                break;
            }
            requested_track = (uint8_t)((requested_track >> 4u) * 10u + (requested_track & 0x0fu));
            if (requested_track == 0u || requested_track > cdrom->disc.track_count ||
                cdrom->disc.tracks[requested_track - 1u].number != requested_track) {
                command_error(cdrom);
                break;
            }
            start_lba = cdrom->disc.tracks[requested_track - 1u].start_lba;
            {
                unsigned absolute = (unsigned)(start_lba + 150u);
                unsigned mm = absolute / (60u * 75u);
                unsigned ss = (absolute / 75u) % 60u;
                unsigned ff = absolute % 75u;
                if (mm > 99u) { command_error(cdrom); break; }
                cdrom->location[0] = (uint8_t)(((mm / 10u) << 4u) | (mm % 10u));
                cdrom->location[1] = (uint8_t)(((ss / 10u) << 4u) | (ss % 10u));
                cdrom->location[2] = (uint8_t)(((ff / 10u) << 4u) | (ff % 10u));
            }
        } else {
            unsigned absolute =
                ((unsigned)(cdrom->location[0] >> 4u) * 10u + (unsigned)(cdrom->location[0] & 0x0fu)) * 60u * 75u +
                ((unsigned)(cdrom->location[1] >> 4u) * 10u + (unsigned)(cdrom->location[1] & 0x0fu)) * 75u +
                (unsigned)(cdrom->location[2] >> 4u) * 10u + (unsigned)(cdrom->location[2] & 0x0fu);
            if (absolute < 150u) { command_error(cdrom); break; }
            start_lba = absolute - 150u;
        }
        if (!psx_disc_get_track_mode(&cdrom->disc, start_lba, &track_mode) ||
            track_mode != PSX_DISC_AUDIO_2352) {
            command_error(cdrom);
            break;
        }
        cdrom->read_active = false;
        cdrom->data_count = 0u;
        cdrom->current_sector_valid = false;
        cdrom->current_sector_mode = 0u;
        reset_cdda_audio(cdrom);
        cdrom->cdda_active = true;
        cdrom->drive_status &= (uint8_t)~0x21u;
        cdrom->drive_status |= 0x80u;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    }
    case 0x02u: { /* Setloc: three BCD MSF bytes. */
        uint8_t minute;
        uint8_t second;
        uint8_t frame;
        if (cdrom->parameter_count < 3u ||
            !pop_parameter(cdrom, &minute) ||
            !pop_parameter(cdrom, &second) ||
            !pop_parameter(cdrom, &frame) ||
            !bcd_valid(minute, 99u) ||
            !bcd_valid(second, 59u) ||
            !bcd_valid(frame, 74u)) {
            /* Validate into temporaries: a malformed command must not leave
             * a partially updated seek address behind. */
            command_error(cdrom);
            break;
        }
        cdrom->location[0] = minute;
        cdrom->location[1] = second;
        cdrom->location[2] = frame;
        cdrom->current_sector_valid = false;
        cdrom->current_sector_mode = 0u;
        cdrom->xa_subheader_valid = false;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    }
    case 0x06u: /* ReadN starts or resumes a continuous sector stream. */
        cdrom->read_active = true;
        if (cdrom->data_count == 0u) {
            /* If software drained the preserved FIFO while paused, resume at
             * the following sector rather than replaying the exhausted one. */
            if ((cdrom->drive_status & 0x02u) != 0u)
                increment_location(cdrom);
            if (!load_current_sector(cdrom)) {
                cdrom->read_active = false;
                command_error(cdrom);
                break;
            }
        } else {
            /* Pause leaves the current sector buffer intact. Resuming must
             * not reload it from the sector start and discard unread bytes. */
            cdrom->drive_status &= (uint8_t)~0x02u;
            cdrom->drive_status |= 0x22u;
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
        cdrom->cdda_active = false;
        cdrom->pending_command = command;
        cdrom->command_cycles_remaining = delay;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    }
    case 0x0bu: /* Mute: silence both CD-DA and XA at the CD output. */
        cdrom->audio_muted = true;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x0cu: /* Demute: restore CD-DA and XA output. */
        cdrom->audio_muted = false;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    case 0x0au: /* Init */
        cdrom->drive_status = 0u;
        cdrom->request = 0u;
        cdrom->data_index = 0u;
        cdrom->data_count = 0u;
        cdrom->current_sector_mode = 0u;
        cdrom->current_sector_valid = false;
        cdrom->read_active = false;
        cdrom->mode = 0u;
        reset_xa_audio(cdrom);
        cdrom->pending_command = 0u;
        cdrom->command_cycles_remaining = 0u;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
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
    case 0x0fu: /* Getparam: status, mode, reserved, XA file, XA channel. */
        (void)push_response(cdrom, cdrom->drive_status);
        (void)push_response(cdrom, cdrom->mode);
        (void)push_response(cdrom, 0u);
        (void)push_response(cdrom, cdrom->xa_filter_file);
        (void)push_response(cdrom, cdrom->xa_filter_channel);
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
    case 0x10u: /* GetlocL: current sector MSF, mode and XA subheader. */
        if (!cdrom->current_sector_valid ||
            cdrom->response_count > PSX_CDROM_FIFO_CAPACITY - 8u) {
            command_error(cdrom);
            break;
        }
        (void)push_response(cdrom, cdrom->location[0]);
        (void)push_response(cdrom, cdrom->location[1]);
        (void)push_response(cdrom, cdrom->location[2]);
        (void)push_response(cdrom, cdrom->current_sector_mode);
        (void)push_response(cdrom, cdrom->xa_subheader_valid
            ? cdrom->xa_subheader.file : 0u);
        (void)push_response(cdrom, cdrom->xa_subheader_valid
            ? cdrom->xa_subheader.channel : 0u);
        (void)push_response(cdrom, cdrom->xa_subheader_valid
            ? cdrom->xa_subheader.submode : 0u);
        (void)push_response(cdrom, cdrom->xa_subheader_valid
            ? cdrom->xa_subheader.coding : 0u);
        command_complete(cdrom, 3u);
        break;
    case 0x15u: /* SeekL: data-sector seek, then Pause-like completion. */
    case 0x16u: { /* SeekP: subchannel-position seek (data-track approximation). */
        if (cdrom->pending_command != 0u || !location_is_on_disc(cdrom)) {
            command_error(cdrom);
            break;
        }
        /* The mounted image layer currently exposes data tracks only. Both
         * commands can move the logical head within that track; real CD-DA
         * Subchannel-Q seeking remains outside this backend's capabilities. */
        cdrom->read_active = false;
        cdrom->cdda_active = false;
        cdrom->data_index = 0u;
        cdrom->data_count = 0u;
        cdrom->current_sector_mode = 0u;
        cdrom->current_sector_valid = false;
        cdrom->drive_status &= (uint8_t)~0xa0u; /* not reading or playing */
        cdrom->pending_command = command;
        cdrom->command_cycles_remaining = PSX_CDROM_SEEK_APPROX_CYCLES;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 3u);
        break;
    }
    case 0x11u: /* GetlocP: synthesized Q position for mounted data tracks. */
        if (!cdrom->current_sector_valid ||
            cdrom->response_count > PSX_CDROM_FIFO_CAPACITY - 8u ||
            !bcd_valid(cdrom->location[0], 99u) ||
            !bcd_valid(cdrom->location[1], 59u) ||
            !bcd_valid(cdrom->location[2], 74u)) {
            command_error(cdrom);
            break;
        } else {
            unsigned absolute = ((unsigned)(cdrom->location[0] >> 4u) * 10u +
                                 (unsigned)(cdrom->location[0] & 0x0fu)) * 60u * 75u +
                                ((unsigned)(cdrom->location[1] >> 4u) * 10u +
                                 (unsigned)(cdrom->location[1] & 0x0fu)) * 75u +
                                (unsigned)(cdrom->location[2] >> 4u) * 10u +
                                (unsigned)(cdrom->location[2] & 0x0fu);
            unsigned disc_lba = absolute >= 150u ? absolute - 150u : 0u;
            size_t track_lba = 0u;
            uint8_t track_number = 0u;
            unsigned rel_min, rel_sec, rel_frame;
            unsigned abs_min = absolute / (60u * 75u);
            unsigned abs_sec = (absolute / 75u) % 60u;
            unsigned abs_frame = absolute % 75u;
            if (abs_min > 99u ||
                !psx_disc_get_track_position(&cdrom->disc, disc_lba,
                                             &track_number, &track_lba)) {
                command_error(cdrom);
                break;
            }
            rel_min = (unsigned)(track_lba / (60u * 75u));
            rel_sec = (unsigned)((track_lba / 75u) % 60u);
            rel_frame = (unsigned)(track_lba % 75u);
            if (rel_min > 99u || track_number == 0u) {
                command_error(cdrom);
                break;
            }
#define PSX_CDROM_TO_BCD(v) ((uint8_t)((((v) / 10u) << 4u) | ((v) % 10u)))
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(track_number));
            (void)push_response(cdrom, 0x01u); /* index 1 */
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(rel_min));
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(rel_sec));
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(rel_frame));
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(abs_min));
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(abs_sec));
            (void)push_response(cdrom, PSX_CDROM_TO_BCD(abs_frame));
#undef PSX_CDROM_TO_BCD
            command_complete(cdrom, 3u);
        }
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
    cdrom->current_sector_mode = 0u;
    cdrom->current_sector_valid = false;
    cdrom->read_active = false;
    cdrom->mode = 0u;
    cdrom->xa_filter_file = 0u;
    cdrom->xa_filter_channel = 0u;
    cdrom->audio_volume_pending[0] = 0x80u;
    cdrom->audio_volume_pending[1] = 0u;
    cdrom->audio_volume_pending[2] = 0x80u;
    cdrom->audio_volume_pending[3] = 0u;
    memcpy(cdrom->audio_volume, cdrom->audio_volume_pending,
           sizeof(cdrom->audio_volume));
    cdrom->audio_muted = false;
    cdrom->audio_adpcm_muted = false;
    reset_xa_audio(cdrom);
    reset_cdda_audio(cdrom);
    cdrom->pending_command = 0u;
    cdrom->command_cycles_remaining = 0u;
    cdrom->location[0] = 0u;
    cdrom->location[1] = 0u;
    cdrom->location[2] = 0u;
    memset(&cdrom->xa_subheader, 0, sizeof(cdrom->xa_subheader));
    cdrom->xa_subheader_valid = false;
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
    cdrom->current_sector_mode = 0u;
    cdrom->current_sector_valid = false;
    cdrom->read_active = false;
    reset_xa_audio(cdrom);
    reset_cdda_audio(cdrom);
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
    cdrom->current_sector_mode = 0u;
    cdrom->current_sector_valid = false;
    cdrom->read_active = false;
    reset_xa_audio(cdrom);
    reset_cdda_audio(cdrom);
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
    cdrom->current_sector_mode = 0u;
    cdrom->current_sector_valid = false;
    cdrom->read_active = false;
    reset_xa_audio(cdrom);
    reset_cdda_audio(cdrom);
    cdrom->drive_status |= 0x01u;
    cdrom->drive_status &= (uint8_t)~0xa0u;
    cdrom->interrupt_flags &= (uint8_t)~0x01u;
}

bool psx_cdrom_advance_sector(PsxCdrom *cdrom)
{
    if (!cdrom || !cdrom->initialized || !cdrom->read_active ||
        cdrom->data_count != 0u)
        return false;
    increment_location(cdrom);
    if (!load_current_sector(cdrom)) {
        cdrom->read_active = false;
        cdrom->drive_status |= 0x01u;
        cdrom->drive_status &= (uint8_t)~0x20u;
        (void)push_response(cdrom, cdrom->drive_status);
        command_complete(cdrom, 5u);
        return false;
    }
    return true;
}

uint32_t psx_cdrom_sector_period_cycles(const PsxCdrom *cdrom)
{
    if (!cdrom || !cdrom->initialized) return 0u;
    return (cdrom->mode & 0x80u) != 0u
        ? PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES
        : PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES;
}

void psx_cdrom_advance_cycles(PsxCdrom *cdrom, uint32_t cycles)
{
    if (!cdrom || !cdrom->initialized ||
        cdrom->pending_command == 0u)
        return;
    if (cycles < cdrom->command_cycles_remaining) {
        cdrom->command_cycles_remaining -= cycles;
        return;
    }

    cdrom->command_cycles_remaining = 0u;
    if (cdrom->pending_command == 0x15u ||
        cdrom->pending_command == 0x16u) {
        PsxDiscTrackMode seek_mode = PSX_DISC_MODE1_2048;
        unsigned minute = (unsigned)(cdrom->location[0] >> 4u) * 10u +
                          (unsigned)(cdrom->location[0] & 0x0fu);
        unsigned second = (unsigned)(cdrom->location[1] >> 4u) * 10u +
                          (unsigned)(cdrom->location[1] & 0x0fu);
        unsigned frame = (unsigned)(cdrom->location[2] >> 4u) * 10u +
                         (unsigned)(cdrom->location[2] & 0x0fu);
        unsigned absolute_frame = minute * 60u * 75u +
                                  second * 75u + frame;
        size_t seek_lba = absolute_frame >= 150u
            ? (size_t)(absolute_frame - 150u) : 0u;
        bool seek_metadata_valid = !cdrom->disc.mounted ||
            (absolute_frame >= 150u &&
             psx_disc_get_track_mode(&cdrom->disc, seek_lba, &seek_mode));
        cdrom->drive_status &= (uint8_t)~0x20u;
        cdrom->drive_status |= 0x02u; /* stopped at the requested position */
        cdrom->current_sector_mode = cdrom->disc.mounted &&
            seek_mode == PSX_DISC_MODE2_2352 ? 2u : 1u;
        cdrom->current_sector_valid = seek_metadata_valid;
        cdrom->xa_subheader_valid = false;
    } else if (cdrom->pending_command == 0x09u) {
        cdrom->read_active = false;
        cdrom->drive_status &= (uint8_t)~0xa0u;
        cdrom->drive_status |= 0x02u;
    } else if (cdrom->pending_command == 0x08u) {
        cdrom->read_active = false;
        cdrom->drive_status &= (uint8_t)~0xa2u;
        cdrom->data_index = 0u;
        cdrom->data_count = 0u;
        cdrom->current_sector_mode = 0u;
        cdrom->current_sector_valid = false;
        cdrom->request = 0u;
    }
    cdrom->pending_command = 0u;
    (void)push_response(cdrom, cdrom->drive_status);
    command_complete(cdrom, 2u);
}

bool psx_cdrom_read_cdda_sector(const PsxCdrom *cdrom, size_t lba,
                                int16_t *interleaved_stereo,
                                size_t frame_capacity, size_t *frames_read)
{
    uint8_t raw[PSX_DISC_AUDIO_SECTOR_SIZE];
    PsxDiscTrackMode mode;
    if (frames_read) *frames_read = 0u;
    if (!cdrom || !cdrom->initialized || !cdrom->disc.mounted ||
        !interleaved_stereo || !frames_read ||
        frame_capacity < PSX_CDROM_CDDA_SECTOR_FRAMES ||
        !psx_disc_get_track_mode(&cdrom->disc, lba, &mode) ||
        mode != PSX_DISC_AUDIO_2352 ||
        !psx_disc_read_audio_sector(&cdrom->disc, lba, raw))
        return false;

    for (size_t frame = 0u; frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
        const size_t offset = frame * 4u;
        const uint16_t left = (uint16_t)((uint16_t)raw[offset] |
                                         ((uint16_t)raw[offset + 1u] << 8u));
        const uint16_t right = (uint16_t)((uint16_t)raw[offset + 2u] |
                                          ((uint16_t)raw[offset + 3u] << 8u));
        interleaved_stereo[frame * 2u] = (int16_t)left;
        interleaved_stereo[frame * 2u + 1u] = (int16_t)right;
    }
    *frames_read = PSX_CDROM_CDDA_SECTOR_FRAMES;
    return true;
}

void psx_cdrom_advance_cdda_cycles(PsxCdrom *cdrom, uint32_t cycles)
{
    uint64_t phase;
    if (!cdrom || !cdrom->initialized || !cdrom->cdda_active) return;
    {
        const uint32_t period = psx_cdrom_sector_period_cycles(cdrom);
        if (period == 0u) return;
        phase = (uint64_t)cdrom->cdda_sector_cycle_phase + cycles;
        while (phase >= period) {
            phase -= period;
        if (!cdda_queue_sector(cdrom)) {
            cdrom->cdda_active = false;
            cdrom->drive_status &= (uint8_t)~0x80u;
            cdrom->drive_status |= 0x02u;
            break;
        }
        }
        cdrom->cdda_sector_cycle_phase = (uint32_t)phase;
    }
}

size_t psx_cdrom_read_cdda_audio(PsxCdrom *cdrom, int16_t *interleaved_stereo,
                                 size_t frame_capacity)
{
    size_t count;
    if (!cdrom || !cdrom->initialized || (!interleaved_stereo && frame_capacity != 0u))
        return 0u;
    count = frame_capacity < cdrom->cdda_pcm_count ? frame_capacity : cdrom->cdda_pcm_count;
    for (size_t i = 0u; i < count; ++i) {
        const size_t slot = ((size_t)cdrom->cdda_pcm_head + i) % PSX_CDROM_CDDA_QUEUE_FRAMES;
        interleaved_stereo[i * 2u] = cdrom->cdda_pcm[slot * 2u];
        interleaved_stereo[i * 2u + 1u] = cdrom->cdda_pcm[slot * 2u + 1u];
    }
    cdrom->cdda_pcm_head = (uint16_t)(((size_t)cdrom->cdda_pcm_head + count) % PSX_CDROM_CDDA_QUEUE_FRAMES);
    cdrom->cdda_pcm_count = (uint16_t)(cdrom->cdda_pcm_count - count);
    return count;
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
           (cdrom->interrupt_flags & cdrom->interrupt_enable & 0x1fu) != 0u;
}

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
        if (cdrom->index == 0u && cdrom->response_count != 0u) {
            *value = cdrom->responses[cdrom->response_head];
            cdrom->response_head = (uint8_t)(
                (cdrom->response_head + 1u) % PSX_CDROM_FIFO_CAPACITY);
            --cdrom->response_count;
        } else {
            *value = 0u;
        }
        return true;
    case 2u:
        if (cdrom->index == 1u) {
            *value = cdrom->interrupt_enable;
        } else if (cdrom->index == 0u) {
            if ((cdrom->request & 0x80u) != 0u &&
                cdrom->data_count != 0u) {
                *value = cdrom->sector_data[cdrom->data_index++];
                --cdrom->data_count;
                if (cdrom->data_count == 0u)
                    cdrom->drive_status &= (uint8_t)~0x20u;
            } else {
                *value = 0u;
            }
        } else {
            *value = 0u;
        }
        return true;
    case 3u:
        if (cdrom->index == 0u || cdrom->index == 2u)
            *value = (uint8_t)(cdrom->interrupt_enable | 0xe0u);
        else
            *value = (uint8_t)(cdrom->interrupt_flags | 0xe0u);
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
            execute_command(cdrom, value);
        } else if (cdrom->index == 3u) {
            cdrom->audio_volume_pending[2] = value;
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
        } else if (cdrom->index == 2u) {
            cdrom->audio_volume_pending[0] = value;
        } else if (cdrom->index == 3u) {
            cdrom->audio_volume_pending[3] = value;
        }
        return true;
    case 3u:
        if (cdrom->index == 0u) {
            /* HCHPCTL: host requests data-buffer reads/writes. */
            cdrom->request = (uint8_t)(value & 0xe0u);
        } else if (cdrom->index == 1u) {
            /* HCLRCTL: acknowledge HC05 interrupt reasons and clear FIFO. */
            cdrom->interrupt_flags &= (uint8_t)~(value & 0x1fu);
            if ((value & 0x40u) != 0u) {
                cdrom->parameter_head = 0u;
                cdrom->parameter_count = 0u;
            }
        } else if (cdrom->index == 2u) {
            cdrom->audio_volume_pending[1] = value;
        } else if (cdrom->index == 3u) {
            cdrom->audio_adpcm_muted = (value & 0x01u) != 0u;
            if ((value & 0x20u) != 0u)
                memcpy(cdrom->audio_volume, cdrom->audio_volume_pending,
                       sizeof(cdrom->audio_volume));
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


bool psx_cdrom_read_xa_audio(PsxCdrom *cdrom, int16_t *left, int16_t *right,
                             size_t max_frames, size_t *frames_read,
                             uint16_t *sample_rate_hz)
{
    size_t count;
    if (!cdrom || !cdrom->initialized || !left || !right ||
        !frames_read || !sample_rate_hz)
        return false;

    count = max_frames < cdrom->xa_pcm_count
        ? max_frames : cdrom->xa_pcm_count;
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
    *frames_read = count;
    *sample_rate_hz = cdrom->xa_pcm_count == 0u
        ? 0u : cdrom->xa_pcm_sample_rate;
    if (cdrom->xa_pcm_count == 0u) {
        cdrom->xa_pcm_head = 0u;
        cdrom->xa_pcm_sample_rate = 0u;
    }
    return true;
}


void psx_cdrom_advance_xa_audio_cycles(PsxCdrom *cdrom, uint32_t cycles)
{
    uint64_t accumulated;
    uint64_t elapsed_frames;
    uint32_t available;

    if (!cdrom || !cdrom->initialized || cycles == 0u ||
        cdrom->xa_audio_clock_rate_hz == 0u)
        return;

    accumulated = cdrom->xa_audio_clock_phase +
        (uint64_t)cycles * cdrom->xa_audio_clock_rate_hz;
    elapsed_frames = accumulated / PSX_CDROM_SYSTEM_CLOCK_HZ;
    cdrom->xa_audio_clock_phase =
        accumulated % PSX_CDROM_SYSTEM_CLOCK_HZ;
    if (elapsed_frames == 0u) return;

    available = cdrom->xa_pcm_count > cdrom->xa_audio_due_frames
        ? (uint32_t)cdrom->xa_pcm_count - cdrom->xa_audio_due_frames : 0u;
    if (elapsed_frames > available) {
        uint64_t missing = elapsed_frames - available;
        uint64_t total = (uint64_t)cdrom->xa_audio_underrun_frames + missing;
        cdrom->xa_audio_underrun_frames = total > UINT32_MAX
            ? UINT32_MAX : (uint32_t)total;
        cdrom->xa_audio_due_frames += available;
    } else {
        cdrom->xa_audio_due_frames += (uint32_t)elapsed_frames;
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
    {
        const uint16_t source_rate = cdrom->xa_pcm_sample_rate;
        if (!psx_cdrom_read_xa_audio(cdrom, left, right, allowed,
                                     frames_read, sample_rate_hz))
            return false;
        /* The untimed reader clears the queue's rate when its final sample
         * is removed. Preserve the rate of the samples just returned.
         */
        if (*frames_read != 0u)
            *sample_rate_hz = source_rate;
    }
    return true;
}
