#include "dreampsx/disc_image.h"

#include <string.h>

static bool equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - ('a' - 'A'));
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - ('a' - 'A'));
        if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
}

static char *skip_spaces(char *p)
{
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

static bool parse_two_digits(const char **cursor, unsigned *value)
{
    const char *p = *cursor;
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9')
        return false;
    *value = (unsigned)(p[0] - '0') * 10u + (unsigned)(p[1] - '0');
    *cursor = p + 2;
    return true;
}

static bool parse_index_time(char *p, size_t *frames)
{
    unsigned minute, second, frame;
    const char *cursor = p;
    if (!parse_two_digits(&cursor, &minute) || *cursor++ != ':' ||
        !parse_two_digits(&cursor, &second) || *cursor++ != ':' ||
        !parse_two_digits(&cursor, &frame) || *cursor != '\0' ||
        second >= 60u || frame >= 75u)
        return false;
    *frames = ((size_t)minute * 60u + second) * 75u + frame;
    return true;
}

static bool parse_track_mode(char *p, PsxDiscTrackMode *mode,
                             uint16_t *sector_size,
                             uint16_t *data_offset)
{
    if (equal_ci(p, "MODE1/2048")) {
        *mode = PSX_DISC_MODE1_2048;
        *sector_size = 2048u;
        *data_offset = 0u;
    } else if (equal_ci(p, "MODE1/2352")) {
        *mode = PSX_DISC_MODE1_2352;
        *sector_size = 2352u;
        *data_offset = 16u;
    } else if (equal_ci(p, "MODE2/2352")) {
        *mode = PSX_DISC_MODE2_2352;
        *sector_size = 2352u;
        *data_offset = 24u;
    } else if (equal_ci(p, "AUDIO")) {
        *mode = PSX_DISC_AUDIO_2352;
        *sector_size = 2352u;
        *data_offset = 0u;
    } else {
        return false;
    }
    return true;
}

bool psx_disc_mount_cue(PsxDiscImage *disc, const char *cue_text,
                        size_t cue_size, const uint8_t *bin_data,
                        size_t bin_size)
{
    typedef struct {
        uint8_t number;
        size_t index_frames;
        uint16_t sector_size;
        uint16_t data_offset;
        PsxDiscTrackMode mode;
        bool index_seen;
    } CueTrack;
    CueTrack parsed[PSX_DISC_MAX_TRACKS];
    size_t position = 0u, track_count = 0u;
    uint16_t common_sector_size = 0u;
    bool file_seen = false;

    if (!disc) return false;
    memset(disc, 0, sizeof(*disc));
    if (!cue_text || cue_size == 0u || !bin_data || bin_size == 0u)
        return false;

    while (position < cue_size) {
        char line[PSX_DISC_CUE_LINE_MAX];
        size_t length = 0u;
        char *p, *command, *argument;
        while (position < cue_size && cue_text[position] != '\n') {
            if (length + 1u >= sizeof(line)) return false;
            line[length++] = cue_text[position++];
        }
        if (position < cue_size && cue_text[position] == '\n') ++position;
        if (length != 0u && line[length - 1u] == '\r') --length;
        line[length] = '\0';
        p = skip_spaces(line);
        if (*p == '\0' || *p == ';') continue;
        command = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        if (*p) *p++ = '\0';
        argument = skip_spaces(p);

        if (equal_ci(command, "FILE")) {
            char *end_quote;
            if (file_seen || *argument != '"') return false;
            end_quote = strchr(argument + 1, '"');
            if (!end_quote || end_quote == argument + 1) return false;
            argument = skip_spaces(end_quote + 1);
            if (!equal_ci(argument, "BINARY")) return false;
            file_seen = true;
        } else if (equal_ci(command, "TRACK")) {
            unsigned number;
            const char *cursor = argument;
            CueTrack *track;
            if (!file_seen || track_count >= PSX_DISC_MAX_TRACKS ||
                !parse_two_digits(&cursor, &number) ||
                number == 0u || number > 99u ||
                (*cursor != ' ' && *cursor != '\t'))
                return false;
            if (track_count != 0u && number <= parsed[track_count - 1u].number)
                return false;
            track = &parsed[track_count];
            memset(track, 0, sizeof(*track));
            track->number = (uint8_t)number;
            if (!parse_track_mode(skip_spaces((char *)cursor), &track->mode,
                                  &track->sector_size, &track->data_offset))
                return false;
            if (common_sector_size != 0u &&
                common_sector_size != track->sector_size)
                return false;
            common_sector_size = track->sector_size;
            ++track_count;
        } else if (equal_ci(command, "INDEX")) {
            unsigned index_number;
            const char *cursor = argument;
            if (track_count == 0u ||
                !parse_two_digits(&cursor, &index_number) ||
                (*cursor != ' ' && *cursor != '\t'))
                return false;
            /* INDEX 00/pregaps are deliberately rejected in this first
             * multi-track implementation; only INDEX 01 defines boundaries. */
            if (index_number != 1u ||
                parsed[track_count - 1u].index_seen)
                return false;
            if (!parse_index_time(skip_spaces((char *)cursor),
                                  &parsed[track_count - 1u].index_frames))
                return false;
            parsed[track_count - 1u].index_seen = true;
        } else if (equal_ci(command, "PREGAP") ||
                   equal_ci(command, "POSTGAP") ||
                   equal_ci(command, "FLAGS") ||
                   equal_ci(command, "ISRC")) {
            return false;
        }
    }

    if (!file_seen || track_count == 0u ||
        bin_size % common_sector_size != 0u)
        return false;
    {
    size_t first_index_frame = parsed[0].index_frames;
    for (size_t i = 0u; i < track_count; ++i) {
        size_t end_frame = i + 1u < track_count
            ? parsed[i + 1u].index_frames
            : bin_size / common_sector_size;
        if (!parsed[i].index_seen ||
            parsed[i].index_frames >= end_frame ||
            end_frame > bin_size / common_sector_size)
            return false;
        if (parsed[i].index_frames < first_index_frame)
            return false;
        disc->tracks[i].number = parsed[i].number;
        disc->tracks[i].start_lba = parsed[i].index_frames - first_index_frame;
        disc->tracks[i].source_start_sector = parsed[i].index_frames;
        disc->tracks[i].sector_count = end_frame - parsed[i].index_frames;
        disc->tracks[i].source_sector_size = parsed[i].sector_size;
        disc->tracks[i].user_data_offset = parsed[i].data_offset;
        disc->tracks[i].mode = parsed[i].mode;
    }
    disc->source = bin_data;
    disc->source_size = bin_size;
    disc->first_sector = first_index_frame;
    disc->sector_count = bin_size / common_sector_size - first_index_frame;
    }

    disc->source_sector_size = common_sector_size;
    disc->user_data_offset = disc->tracks[0].user_data_offset;
    disc->mode = disc->tracks[0].mode;
    disc->track_count = track_count;
    disc->mounted = true;
    return true;
}

bool psx_disc_mount_reader(PsxDiscImage *disc, size_t source_size, PsxDiscTrackMode mode, PsxDiscReadAt read_at, void *read_context)
{
    uint16_t sector_size, data_offset;
    if (!disc) return false;
    memset(disc, 0, sizeof(*disc));
    if (!read_at || source_size == 0u) return false;
    if (mode == PSX_DISC_MODE1_2048) { sector_size = 2048u; data_offset = 0u; }
    else if (mode == PSX_DISC_MODE1_2352) { sector_size = 2352u; data_offset = 16u; }
    else if (mode == PSX_DISC_MODE2_2352) { sector_size = 2352u; data_offset = 24u; }
    else if (mode == PSX_DISC_AUDIO_2352) { sector_size = 2352u; data_offset = 0u; }
    else return false;
    if (source_size % sector_size != 0u) return false;
    disc->source_size = source_size; disc->source_sector_size = sector_size;
    disc->user_data_offset = data_offset; disc->mode = mode;
    disc->read_at = read_at; disc->read_context = read_context;
    disc->sector_count = source_size / sector_size; disc->mounted = true;
    return true;
}

bool psx_disc_get_track_position(const PsxDiscImage *disc, size_t lba,
                                 uint8_t *track_number, size_t *track_lba)
{
    if (!disc || !disc->mounted || lba >= disc->sector_count)
        return false;
    if (disc->track_count == 0u) {
        if (track_number) *track_number = 1u;
        if (track_lba) *track_lba = lba;
        return true;
    }
    for (size_t i = 0u; i < disc->track_count; ++i) {
        const PsxDiscTrack *track = &disc->tracks[i];
        if (lba >= track->start_lba &&
            lba - track->start_lba < track->sector_count) {
            if (track_number) *track_number = track->number;
            if (track_lba) *track_lba = lba - track->start_lba;
            return true;
        }
    }
    return false;
}

bool psx_disc_get_track_mode(const PsxDiscImage *disc, size_t lba,
                             PsxDiscTrackMode *mode)
{
    if (!disc || !disc->mounted || !mode || lba >= disc->sector_count)
        return false;
    if (disc->track_count == 0u) {
        *mode = disc->mode;
        return true;
    }
    for (size_t i = 0u; i < disc->track_count; ++i) {
        const PsxDiscTrack *track = &disc->tracks[i];
        if (lba >= track->start_lba &&
            lba - track->start_lba < track->sector_count) {
            *mode = track->mode;
            return true;
        }
    }
    return false;
}

static bool disc_read_raw_sector(const PsxDiscImage *disc, size_t lba,
                                 uint8_t raw[2352],
                                 const PsxDiscTrack **track_out)
{
    const PsxDiscTrack *track = NULL;
    size_t sector, offset;
    if (!disc || !disc->mounted || lba >= disc->sector_count)
        return false;
    if (disc->track_count != 0u) {
        for (size_t i = 0u; i < disc->track_count; ++i) {
            const PsxDiscTrack *candidate = &disc->tracks[i];
            if (lba >= candidate->start_lba &&
                lba - candidate->start_lba < candidate->sector_count) {
                track = candidate;
                break;
            }
        }
        if (!track) return false;
        sector = track->source_start_sector + (lba - track->start_lba);
    } else {
        if (disc->source_sector_size != 2048u &&
            disc->source_sector_size != 2352u)
            return false;
        track = NULL;
        sector = disc->first_sector + lba;
    }
    {
        uint16_t sector_size = track ? track->source_sector_size
                                     : disc->source_sector_size;
        if (sector_size == 0u || sector_size > 2352u ||
            sector > SIZE_MAX / sector_size)
            return false;
        offset = sector * sector_size;
        if (offset > disc->source_size ||
            disc->source_size - offset < sector_size)
            return false;
        if (disc->read_at) {
            if (!disc->read_at(disc->read_context, offset, raw, sector_size))
                return false;
        } else {
            if (!disc->source) return false;
            memcpy(raw, disc->source + offset, sector_size);
        }
    }
    if (track_out) *track_out = track;
    return true;
}

bool psx_disc_read_audio_sector(const PsxDiscImage *disc, size_t lba,
                                uint8_t destination[PSX_DISC_AUDIO_SECTOR_SIZE])
{
    uint8_t raw[PSX_DISC_AUDIO_SECTOR_SIZE];
    const PsxDiscTrack *track = NULL;
    if (!disc || !disc->mounted || !destination ||
        !disc_read_raw_sector(disc, lba, raw, &track))
        return false;
    if ((track ? track->mode : disc->mode) != PSX_DISC_AUDIO_2352 ||
        (track ? track->source_sector_size : disc->source_sector_size) !=
            PSX_DISC_AUDIO_SECTOR_SIZE)
        return false;
    memcpy(destination, raw, sizeof(raw));
    return true;
}

void psx_disc_unmount(PsxDiscImage *disc)
{
    if (disc) memset(disc, 0, sizeof(*disc));
}

bool psx_disc_read_sector(const PsxDiscImage *disc, size_t lba,
                          uint8_t destination[PSX_DISC_SECTOR_DATA_SIZE])
{
    uint8_t raw[2352];
    const PsxDiscTrack *track = NULL;
    PsxDiscTrackMode mode;
    uint16_t sector_size, data_offset;
    if (!disc || !disc->mounted || !destination ||
        (!disc->source && !disc->read_at) ||
        !disc_read_raw_sector(disc, lba, raw, &track))
        return false;
    mode = track ? track->mode : disc->mode;
    sector_size = track ? track->source_sector_size : disc->source_sector_size;
    data_offset = track ? track->user_data_offset : disc->user_data_offset;
    if (mode == PSX_DISC_MODE1_2048 && sector_size == 2048u &&
        data_offset == 0u) {
        memcpy(destination, raw, 2048u);
        return true;
    }
    if (mode == PSX_DISC_MODE1_2352 && sector_size == 2352u &&
        data_offset == 16u && raw[15] == 1u) { }
    else if (mode == PSX_DISC_MODE2_2352 && sector_size == 2352u &&
             data_offset == 24u && raw[15] == 2u &&
             memcmp(raw + 16u, raw + 20u, 4u) == 0 &&
             (raw[18] & 0x20u) == 0u) { }
    else return false;
    if (raw[0] != 0u || raw[11] != 0u ||
        raw[1] != 0xffu || raw[10] != 0xffu)
        return false;
    for (unsigned i = 2u; i < 10u; ++i)
        if (raw[i] != 0xffu) return false;
    memcpy(destination, raw + data_offset, 2048u);
    return true;
}

bool psx_disc_read_sector_form2_ex(const PsxDiscImage *disc, size_t lba, uint8_t destination[PSX_DISC_SECTOR_FORM2_DATA_SIZE], PsxDiscXaSubheader *subheader)
{
    uint8_t raw[2352];
    const PsxDiscTrack *track = NULL;
    PsxDiscTrackMode mode;
    uint16_t sector_size, data_offset;
    if (!disc || !disc->mounted || !destination ||
        (!disc->source && !disc->read_at) ||
        !disc_read_raw_sector(disc, lba, raw, &track))
        return false;
    mode = track ? track->mode : disc->mode;
    sector_size = track ? track->source_sector_size : disc->source_sector_size;
    data_offset = track ? track->user_data_offset : disc->user_data_offset;
    if (mode != PSX_DISC_MODE2_2352 || sector_size != 2352u ||
        data_offset != 24u || raw[0] != 0u || raw[11] != 0u ||
        raw[1] != 0xffu || raw[10] != 0xffu || raw[15] != 2u ||
        memcmp(raw + 16u, raw + 20u, 4u) != 0 ||
        (raw[18] & 0x20u) == 0u)
        return false;
    for (unsigned i = 2u; i < 10u; ++i)
        if (raw[i] != 0xffu) return false;
    memcpy(destination, raw + 24u, PSX_DISC_SECTOR_FORM2_DATA_SIZE);
    if (subheader) { subheader->file = raw[16]; subheader->channel = raw[17]; subheader->submode = raw[18]; subheader->coding = raw[19]; }
    return true;
}

bool psx_disc_read_sector_form2(
    const PsxDiscImage *disc, size_t lba,
    uint8_t destination[PSX_DISC_SECTOR_FORM2_DATA_SIZE])
{
    return psx_disc_read_sector_form2_ex(disc, lba, destination, NULL);
}


bool psx_disc_xa_audio_format(const PsxDiscXaSubheader *subheader,
                              PsxDiscXaAudioFormat *format)
{
    unsigned rate_code, depth_code;

    if (!subheader || !format ||
        (subheader->submode & 0x04u) == 0u ||
        (subheader->submode & 0x20u) == 0u)
        return false;

    /* XA coding byte: bit 0 stereo, bit 2 rate, bit 4 depth,
     * bit 6 emphasis. Bits 1, 3, 5 and 7 are reserved. */
    if ((subheader->coding & 0xaau) != 0u)
        return false;
    rate_code = (unsigned)((subheader->coding >> 2u) & 0x03u);
    depth_code = (unsigned)((subheader->coding >> 4u) & 0x03u);
    if (rate_code > 1u || depth_code > 1u)
        return false;

    format->sample_rate_hz = rate_code == 0u ? 37800u : 18900u;
    format->channels = (subheader->coding & 0x01u) != 0u ? 2u : 1u;
    format->bits_per_sample = depth_code == 0u ? 4u : 8u;
    format->emphasis = (subheader->coding & 0x40u) != 0u;
    return true;
}
